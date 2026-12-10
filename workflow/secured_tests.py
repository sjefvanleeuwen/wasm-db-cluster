"""Exercise the public workflow adapter against the running three-voter HTTPS cluster."""


def exercise_cases(api, submit, token, leader):
    alice = token('alice')
    bob = token('bob')
    reviewer = token('reviewer')
    submit('secIdentity', actor='root', subject='reviewer', value={'tenant': 'A', 'roles': ['writer']})
    graph = {'id': 'OrderApproval', 'version': 'v1', 'initial': 'draft',
             'steps': {'draft': {'send': 'review'}, 'review': {'approve': 'done'}, 'done': {}}}
    publish = {'op': 'workflowPublish', 'tenant': 'A', 'ik': 'orders-publish', 'graph': graph}
    case = {'tenant': 'A', 'instance': 'order42'}
    pin = {**case, 'definition': graph['id'], 'version': graph['version']}
    start = {**pin, 'op': 'workflowStart', 'at': 100, 'ik': 'orders-start'}
    signal = {**pin, 'op': 'workflowSignal', 'at': 200, 'event': 'send', 'expected': 1, 'ik': 'orders-submit'}
    query = {**case, 'op': 'workflowState'}

    def request(body, credentials, expected=200, node=leader):
        status, response = api(node, body, credentials)
        assert status == expected, (body['op'], status, response)
        return response

    def grant(key, table, action):
        submit('secPolicy', actor='root', key=key, value={
            'effect': 'allow', 'action': action, 'role': 'writer', 'table': table, 'columns': '*'})

    request({**publish, 'ik': 'denied-publish'}, alice, 403)
    grant('wf-publish', 'WorkflowDefinition', 'write')
    published = request(publish, alice)
    assert request(publish, alice) == published
    alternate = {**graph, 'initial': 'review'}
    conflict = {**publish, 'ik': 'orders-redefine', 'graph': alternate}
    rejected = request(conflict, alice, 409)
    assert rejected['outcome'] == 'workflow-conflict' and request(conflict, alice, 409) == rejected
    request({**start, 'ik': 'denied-start'}, alice, 403)
    for action in ('read', 'write', 'history'):
        grant('wf-case-' + action, 'WorkflowCase', action)

    started = request(start, alice)
    assert request(start, alice) == started
    request({**publish, 'ik': 'orders-publish-b', 'tenant': 'B', 'graph': alternate}, bob)
    request({**start, 'tenant': 'B'}, bob)
    assert request({**query, 'tenant': 'B'}, bob)['state']['state'] == 'review'
    request(query, bob, 403)
    request({**signal, 'ik': 'orders-foreign'}, bob, 403)
    request({**signal, 'version': 'v2', 'ik': 'orders-unknown'}, reviewer, 409)
    assert request(query, alice)['state']['state'] == 'draft'
    submitted = request(signal, reviewer)
    assert request(signal, reviewer) == submitted
    current = request(query, alice)['state']
    assert (current['state'], current['instanceRevision'], current['actor'], current['terminal']) == (
        'review', 2, 'reviewer', False)
    assert current['dataRevision'] == submitted['revision']
    assert request({**query, 'revision': started['revision'], 'at': 250}, alice)['state']['actor'] == 'alice'
    assert request({**query, 'revision': submitted['revision'], 'at': 199}, alice)['state']['state'] == 'draft'
    assert request({**query, 'revision': submitted['revision'], 'at': 200}, alice)['state']['state'] == 'review'
    request({**query, 'revision': started['revision'], 'at': 99}, alice, 404)
    stale = {**signal, 'event': 'approve', 'ik': 'orders-stale'}
    rejection = request(stale, reviewer, 409)
    assert rejection['outcome'] == 'workflow-conflict' and request(stale, reviewer, 409) == rejection

    submit('secPolicy', actor='root', key='wf-case-history', value=None)
    request({**query, 'at': 150}, alice, 404)
    assert request(query, alice)['state'] == current
    grant('wf-case-history', 'WorkflowCase', 'history')
    submit('secPolicy', actor='root', key='wf-hide-author', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase', 'columns': ['actor']})
    assert 'actor' not in request({**query, 'at': 250}, alice)['state']
    assert request({**query, 'at': 250}, reviewer)['state']['actor'] == 'reviewer'
    submit('secPolicy', actor='root', key='wf-case-write', value=None)
    request(signal, reviewer, 403)
    grant('wf-case-write', 'WorkflowCase', 'write')

    def verify_after_failover(new_leader):
        assert request(signal, reviewer, node=new_leader) == submitted
        assert request(query, reviewer, node=new_leader)['state'] == current
        final = {**signal, 'at': 300, 'event': 'approve', 'expected': 2, 'ik': 'orders-approve'}
        receipt = request(final, reviewer, node=new_leader)
        state = request(query, reviewer, node=new_leader)['state']
        assert state['state'] == 'done' and state['terminal'] and state['dataRevision'] == receipt['revision']
        assert request({**query, 'tenant': 'B'}, bob, node=new_leader)['state']['instanceRevision'] == 1
        print('PASS: authenticated version-pinned workflow, tenant isolation, historical state, revocation and durable failover receipts')

    return verify_after_failover
