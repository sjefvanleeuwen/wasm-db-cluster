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
    boundary_definition, _ = deploy('boundary.bpmn', 'boundaryReview', 'boundary-package')
    boundary_correlation, _ = deploy('boundary-correlation.bpmn', 'correlatedBoundary', 'boundary-message-package')
    receive_definition, _ = deploy('boundary-receive.bpmn', 'boundaryReceive', 'boundary-receive-package')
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

    def boundary_case(instance, definition, values=None):
        body = {**definition, 'instance': instance}
        lookup = {'op': 'workflowState', 'tenant': 'A', 'instance': instance}
        request({'op': 'workflowTokenStart', **body, 'at': 100, 'ik': f'{instance}-start', 'values': values or {}})
        state = request(lookup)['state']
        return body, lookup, {task['element']: task for task in state['work']}

    kept_pin, kept_query, kept_work = boundary_case('boundary-continues', boundary_definition)
    owner = kept_work['review']['activation']
    reminder = kept_work['reminder']
    assert reminder['attachedTo'] == owner and reminder['due'] == 2100
    remind = {'op': 'workflowTokenFire', **kept_pin, 'at': 2100, 'ik': 'boundary-reminder-fired',
              'expected': 1, 'activation': reminder['activation']}
    reminded = request(remind)
    kept = request(kept_query)['state']
    assert {task['element'] for task in kept['work']} == {'review', 'status', 'deadline', 'cancel', 'reminderTask'}

    cancelled_pin, cancelled_query, cancelled_work = boundary_case('boundary-interrupts', boundary_definition)
    cancelled_armed = request(cancelled_query)['state']
    boundary_pin, boundary_query, boundary_work = boundary_case(
        'boundary-correlates', boundary_correlation, {'order': 'supplier-42'})
    correlated_armed = request(boundary_query)['state']
    assert boundary_work['cancel']['correlated']
    assert boundary_work['cancel']['attachedTo'] == boundary_work['review']['activation']
    receive_pin, receive_query, receive_work = boundary_case('boundary-receive-case', receive_definition)
    receive_armed = request(receive_query)['state']
    assert receive_work['deadline']['attachedTo'] == receive_work['inbox']['activation']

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
    assert request(kept_query)['state'] == kept and request(remind) == reminded
    assert request(cancelled_query)['state'] == cancelled_armed
    assert request(boundary_query)['state'] == correlated_armed
    assert request(receive_query)['state'] == receive_armed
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

    duplicate = {**remind, 'expected': 2, 'ik': 'boundary-reminder-again'}
    assert request(duplicate, 409)['outcome'] == 'workflow-invalid'
    signal = {'op': 'workflowTokenTrigger', **kept_pin, 'at': 2200, 'ik': 'boundary-status-delivered',
              'expected': 2, 'activation': kept_work['status']['activation'], 'ref': 'statusUpdate'}
    signaled = request(signal)
    assert request(signal) == signaled
    current = request(kept_query)['state']
    listener = next(task for task in current['work'] if task['element'] == 'status')
    assert listener['activation'] != kept_work['status']['activation'] and listener['attachedTo'] == owner
    assert 'reminder' not in {task['element'] for task in current['work']}
    complete = {'op': 'workflowTokenComplete', **kept_pin, 'at': 2300, 'ik': 'boundary-normal-finish',
                'expected': 3, 'activation': owner, 'values': {}}
    request(complete)
    handlers = request(kept_query)['state']
    assert handlers['state'] == 'waiting' and {task['element'] for task in handlers['work']} == {'reminderTask', 'noticeTask'}
    for expected, task in enumerate(handlers['work'], start=4):
        request({**complete, 'expected': expected, 'activation': task['activation'], 'ik': f'boundary-branch-{expected}'})
    assert request(kept_query)['state']['terminal']

    expire = {'op': 'workflowTokenFire', **cancelled_pin, 'at': 5100, 'ik': 'boundary-expired',
              'expected': 1, 'activation': cancelled_work['deadline']['activation']}
    expiry = request(expire)
    assert request(expire) == expiry
    terminal = request(cancelled_query)['state']
    trace = {(event['type'], event['element']) for event in terminal['trace']}
    assert terminal['terminal'] and not terminal['work']
    assert {('activity.discard', 'review'), ('activity.discard', 'reminder'), ('flow.take', 'expire')} <= trace
    assert ('flow.take', 'finish') not in trace
    request({**complete, **cancelled_pin, 'at': 5200, 'expected': 2, 'ik': 'boundary-cancelled-finish',
             'activation': cancelled_work['review']['activation']}, 409)

    cancel = {'op': 'workflowTokenDeliver', **boundary_pin, 'at': 200, 'ik': 'boundary-correlated-cancel',
              'expected': 1, 'ref': 'cancellation', 'values': {'incomingOrder': 'supplier-42'}}
    request(cancel, 403, outside)
    assert request({**cancel, 'ik': 'boundary-unmatched-cancel', 'values': {'incomingOrder': 'supplier-43'}},
                   409)['outcome'] == 'workflow-invalid'
    assert request(boundary_query)['state'] == correlated_armed
    cancellation = request(cancel)
    assert request(cancel) == cancellation
    assert request(boundary_query)['state']['terminal']

    receive = {'op': 'workflowTokenTrigger', **receive_pin, 'at': 200, 'ik': 'boundary-receive-response',
               'expected': 1, 'activation': receive_work['inbox']['activation'], 'ref': 'shipmentResponse'}
    response = request(receive)
    assert request(receive) == response
    received = request(receive_query)['state']
    assert received['terminal'] and not received['work']
    assert ('activity.discard', 'deadline') in {(event['type'], event['element']) for event in received['trace']}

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
    print('PASS: durable BPMN markings, boundary and correlation waits, receipts and history across snapshot catch-up and failover')
