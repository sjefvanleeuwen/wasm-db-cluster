"""Verify committed BPMN markings, immutable publication and Raft recovery."""

import json
from pathlib import Path
import subprocess
import time


def verify_token_journal(executor, api, submit, token, leader, until, call, start, stop):
    fixtures = Path(__file__).parent / 'fixtures' / 'execution'
    alice = token('alice')
    submit('secIdentity', actor='root', subject='outside', value={'tenant': 'B', 'roles': ['writer']})
    outside = token('outside')
    for action in ('read', 'write', 'history'):
        for table in ('WorkflowDefinition', 'WorkflowCase'):
            submit('secPolicy', actor='root', key=f'token-{table}-{action}', value={
                'effect': 'allow', 'action': action, 'role': 'writer', 'table': table, 'columns': '*'})

    def request(body, status=200, actor=alice):
        def once():
            elected = leader()
            if elected is None:
                return None
            actual, result = api(elected, body, actor)
            if actual == 503 and result.get('error') in (
                'Leader/quorum unavailable', 'Quorum unavailable; retry with same idempotency key'
            ):
                return None
            assert actual == status, (body, actual, result)
            return result
        return until(once)

    def deploy(file, definition, draft):
        raw = subprocess.check_output([executor, '--package', str(fixtures / file), 'v1']).strip()
        package = json.loads(raw)
        assert package['format'] == 'raftdb-bpmn-token-bundle-v1'
        fragments = [raw[i:i+96].hex() for i in range(0, len(raw), 96)]
        scope = {'tenant': 'A', 'definition': definition, 'version': 'v1'}
        upload = {'tenant': 'A', 'draft': draft}
        request({'op': 'workflowDraft', **scope, **upload, 'ik': f'{draft}-draft', 'parts': len(fragments)})
        for index, chunk in enumerate(fragments):
            request({'op': 'workflowPart', **upload, 'ik': f'{draft}-{index}', 'index': index, 'hex': chunk})
        command = {'op': 'workflowDeploy', **upload, 'ik': f'{draft}-deploy'}
        receipt = request(command)
        assert request(command) == receipt
        publication = request({'op': 'workflowDefinition', **scope})
        assert publication['format'] == package['format']
        assert publication['bundle'] == package['source']
        assert publication['revision'] == receipt['publicationRevision']
        assert len(publication['program']['fingerprint']) == 64
        return scope, publication

    definition, publication = deploy('parallel.bpmn', 'parallel', 'parallel-package')
    race_definition, _ = deploy('event-based.bpmn', 'eventRace', 'event-package')
    timer_definition, _ = deploy('timer.bpmn', 'timerRace', 'timer-package')
    correlation_definition, _ = deploy('correlation.bpmn', 'correlatedOrder', 'correlation-package')
    graph = {'id': 'parallel', 'version': 'v1', 'initial': 'done', 'steps': {'done': {}}}
    collision = {'op': 'workflowPublish', 'tenant': 'A', 'ik': 'token-compact-collision', 'graph': graph}
    assert request(collision, 409)['outcome'] == 'workflow-conflict'
    assert request({'op': 'workflowDefinition', **definition}) == publication

    pin = {**definition, 'instance': 'parallel-case'}
    query = {'op': 'workflowState', 'tenant': 'A', 'instance': pin['instance']}
    original_data = {'quantity': 125.5, 'verified': True, 'reference': 'order-42'}
    begun = {'op': 'workflowTokenStart', **pin, 'at': 100, 'ik': 'token-start', 'values': original_data}
    request(begun, 403, outside)
    started = request(begun)
    assert request(begun) == started
    active = request(query)['state']
    assert active['programFingerprint'] == publication['program']['fingerprint']
    assert active['state'] == 'waiting' and active['dataRevision'] == started['revision']
    assert active['data'] == original_data
    assert [task['element'] for task in active['work']] == ['approve', 'check']

    race_pin = {**race_definition, 'instance': 'event-case'}
    race_query = {'op': 'workflowState', 'tenant': 'A', 'instance': race_pin['instance']}
    request({'op': 'workflowTokenStart', **race_pin, 'at': 100, 'ik': 'event-start', 'values': {}})
    armed = request(race_query)['state']
    assert [task['trigger'] for task in armed['work']] == ['readySignal', 'cancelRequest']
    timer_pin = {**timer_definition, 'instance': 'timer-case'}
    timer_query = {'op': 'workflowState', 'tenant': 'A', 'instance': timer_pin['instance']}
    timer_start = {'op': 'workflowTokenStart', **timer_pin, 'at': 100, 'ik': 'timer-start', 'values': {}}
    request(timer_start)
    timer_armed = request(timer_query)['state']
    deadline = timer_armed['work'][1]
    assert deadline['element'] == 'deadline' and deadline['due'] == 5350
    fire = {'op': 'workflowTokenFire', **timer_pin, 'at': 5350, 'ik': 'timer-fire',
            'expected': 1, 'activation': deadline['activation']}
    assert request({**fire, 'at': 5349, 'ik': 'timer-too-early'}, 409)['outcome'] == 'workflow-invalid'
    assert request(timer_query)['state'] == timer_armed
    future = int(time.time() * 1000) + 60_000
    request({**timer_start, 'instance': 'future-timer', 'at': future, 'ik': 'future-timer-start'})
    future_query = {**timer_query, 'instance': 'future-timer', 'at': future}
    future_work = request(future_query)['state']['work'][1]
    assert request({**fire, 'instance': 'future-timer', 'activation': future_work['activation'],
                    'at': future_work['due'], 'ik': 'future-timer-fire'}, 409)['outcome'] == 'workflow-invalid'
    correlation_pin = {**correlation_definition, 'instance': 'correlated-case'}
    correlation_query = {'op': 'workflowState', 'tenant': 'A', 'instance': correlation_pin['instance']}
    request({'op': 'workflowTokenStart', **correlation_pin, 'at': 100, 'ik': 'correlation-start',
             'values': {'order': 'supplier-42', 'attempt': 1}})
    amendment, listening = request(correlation_query)['state']['work']
    request({'op': 'workflowTokenComplete', **correlation_pin, 'at': 200, 'ik': 'correlation-amendment',
             'expected': 1, 'activation': amendment['activation'], 'values': {'newAttempt': 2}})
    subscription = request(correlation_query)['state']
    ack = {'op': 'workflowTokenDeliver', **correlation_pin, 'at': 300, 'ik': 'correlation-deliver',
           'expected': 2, 'ref': 'acknowledgement',
           'values': {'incomingOrder': 'supplier-42', 'incomingAttempt': 2}}
    assert listening['correlated'] and subscription['work'] == [listening] and subscription['data']['attempt'] == 2
    unbound = {key: value for key, value in ack.items() if key != 'values'}
    unbound.update(op='workflowTokenTrigger', activation=subscription['work'][0]['activation'],
                   ik='correlation-unbound')
    assert request(unbound, 409)['outcome'] == 'workflow-invalid'
    for reason, order, attempt in (('stale', 'supplier-42', 1), ('typed', 'supplier-42', '2'),
                                   ('other', 'supplier-43', 2)):
        incoming = {'incomingOrder': order, 'incomingAttempt': attempt}
        assert request({**ack, 'values': incoming, 'ik': f'correlation-{reason}'}, 409)['outcome'] == 'workflow-invalid'
    assert request(correlation_query)['state'] == subscription
    first, second = [task['activation'] for task in active['work']]
    finish_first = {'op': 'workflowTokenComplete', **pin, 'at': 200, 'ik': 'token-first',
                    'expected': 1, 'activation': first, 'values': {}}
    wrong = {**finish_first, 'ik': 'token-wrong', 'activation': 100}
    assert request(wrong, 409)['outcome'] == 'workflow-invalid'
    assert request(query)['state'] == active

    original_leader = until(leader)
    lagging = next(i for i in range(3) if i != original_leader)
    stop(lagging)
    partial_receipt = request(finish_first)
    marked = request(query)['state']
    assert marked['state'] == 'waiting' and marked['tokens'] == {'approved': 1}
    assert marked['work'] == [active['work'][1]]
    snapshot = call(original_leader, 'compact')['base']
    assert snapshot >= partial_receipt['revision']
    start(lagging)
    until(lambda: True if call(lagging, 'status')['base'] >= snapshot else None)
    stop(original_leader)
    assert request(query)['state'] == marked
    assert request(race_query)['state'] == armed
    assert request(timer_query)['state'] == timer_armed
    assert request(correlation_query)['state'] == subscription
    assert request(finish_first) == partial_receipt
    stale = {**finish_first, 'activation': second, 'ik': 'token-stale'}
    assert request(stale, 409)['outcome'] == 'workflow-conflict'

    trigger = {'op': 'workflowTokenTrigger', **race_pin, 'at': 200, 'ik': 'event-win',
               'expected': 1, 'activation': armed['work'][1]['activation'], 'ref': 'cancelRequest'}
    fired = request(trigger)
    assert request(trigger) == fired
    race_done = request(race_query)['state']
    assert race_done['terminal'] and not race_done['work']
    race_trace = {(event['type'], event['element']) for event in race_done['trace']}
    assert ('activity.discard', 'ready') in race_trace and ('flow.take', 'cancelWork') in race_trace
    timer_receipt = request(fire)
    assert request(fire) == timer_receipt
    timer_done = request(timer_query)['state']
    timer_trace = {(event['type'], event['element']) for event in timer_done['trace']}
    assert timer_done['terminal'] and not timer_done['work']
    assert ('activity.timeout', 'deadline') in timer_trace and ('activity.discard', 'reply') in timer_trace
    correlated_receipt = request(ack)
    assert request(ack) == correlated_receipt
    correlated = request(correlation_query)['state']
    assert correlated['terminal'] and correlated['data']['attempt'] == 2
    assert ('activity.catch', 'received') in {(event['type'], event['element']) for event in correlated['trace']}

    finish_second = {**finish_first, 'at': 300, 'ik': 'token-second', 'expected': 2, 'activation': second}
    last = request(finish_second)
    final = request(query)['state']
    assert final['terminal'] and final['state'] == 'completed' and final['dataRevision'] == last['revision']
    assert final['instanceRevision'] == 3 and not final['tokens'] and not final['work']
    assert final['data'] == original_data
    assert request({**query, 'revision': partial_receipt['revision']})['state'] == marked
    assert request({**query, 'at': 150})['state'] == active
    request(query, 403, outside)
    start(original_leader)
    print('PASS: immutable BPMN programs, token checkpoints, event waits, receipts, and history across snapshot catch-up and failover')
