"""Real Raft acceptance for governed signal proposals and independent review."""

import os
from pathlib import Path
import subprocess


def verify_actions(request, token, leader, until, call, start, stop, stopped, mcp, definition, version):
    tenant = 'A'
    proposer, delegate, reviewer, starter, outsider = (
        'action-proposer', 'action-delegate', 'action-reviewer', 'action-starter', 'action-outsider')
    serial = 0

    def admin(op, **fields):
        nonlocal serial
        serial += 1
        result = request({'op': op, 'ik': f'action-admin-{serial:04}', **fields}, token('root'))
        assert result['outcome'] == 'applied', result

    for subject, owner in ((proposer, 'A'), (delegate, 'A'), (reviewer, 'A'),
                           (starter, 'A'), (outsider, 'B')):
        admin('secIdentity', subject=subject, value={'tenant': owner, 'roles': []})

    def policy(key, subject, action, table, *, where=None, effect='allow'):
        value = {'effect': effect, 'action': action, 'subject': subject, 'table': table, 'columns': '*'}
        if where:
            value['where'] = {'field': where[0], 'equals': where[1]}
        admin('secPolicy', key=key, value=value)

    for index, name in enumerate((proposer, delegate, reviewer)):
        for mode in ('read', 'history'):
            policy(f'action-case-{index}-{mode}', name, mode, 'WorkflowCase', where=('definition', definition))
            policy(f'action-proposal-{index}-{mode}', name, mode, 'WorkflowActionProposal',
                   where=('definition', definition))
            policy(f'action-definition-{index}-{mode}', name, mode, 'WorkflowDefinition',
                   where=('definition', definition))
    policy('action-propose', proposer, 'write', 'WorkflowActionProposal', where=('definition', definition))
    policy('action-case-start', starter, 'write', 'WorkflowCase', where=('definition', definition))
    reviewer_policy = 'action-approve'
    policy(reviewer_policy, reviewer, 'write', 'WorkflowActionApproval', where=('definition', definition))
    policy('action-case-write', delegate, 'write', 'WorkflowActionCase', where=('definition', definition))
    execution_policy = 'action-execute'
    policy(execution_policy, delegate, 'write', 'WorkflowActionExecution', where=('definition', definition))

    def invoke(op, actor, status=200, **details):
        return request({'op': op, 'tenant': tenant, **details}, token(actor), status)

    def start_case(instance):
        result = invoke('workflowStart', starter, definition=definition, version=version,
                        instance=instance, at=10, ik='start-' + instance)
        assert result['outcome'] == 'applied', result

    def task(instance, actor=delegate):
        return invoke('workflowTask', actor, instance=instance)

    def read_action(proposal, actor=delegate, **coordinates):
        return invoke('workflowActionGet', actor, proposal=proposal, **coordinates)

    def propose(instance, proposal_id):
        observed = task(instance, proposer)
        assert observed['proposalActions'], observed
        action = observed['proposalActions'][0]
        fields = {'instance': instance, 'delegate': delegate, 'expected': observed['state']['instanceRevision'],
                  'stepToken': observed['state']['stepToken'], 'action': action, 'ik': proposal_id}
        receipt = invoke('workflowActionPropose', proposer, **fields)
        assert invoke('workflowActionPropose', proposer, **fields) == receipt
        assert receipt['state'] == 'pending' and receipt['proposal'] == proposal_id, receipt
        return receipt, observed, action

    def review(proposal, decision='approve'):
        fields = {'proposal': proposal['proposal'], 'expected': proposal['revision'],
                  'decision': decision, 'ik': 'review-' + proposal['proposal']}
        result = invoke('workflowActionReview', reviewer, **fields)
        assert invoke('workflowActionReview', reviewer, **fields) == result
        return result

    def execute(approval, key):
        return invoke('workflowActionExecute', delegate,
                      proposal=approval['proposal'], expected=approval['approvalRevision'], ik=key)

    for instance in ('governed-allow', 'governed-revoked', 'governed-stale',
                     'governed-review-revoked', 'governed-reject', 'governed-mcp'):
        start_case(instance)

    assert task('governed-allow', actor=delegate)['proposalActions'] == []
    proposer_task = task('governed-allow', actor=proposer)
    assert proposer_task['proposalActions'], proposer_task
    observed_for_bad = proposer_task
    bad_action = observed_for_bad['proposalActions'][0]
    invoke('workflowActionPropose', proposer, status=409, instance='governed-allow', delegate=delegate,
           expected=observed_for_bad['state']['instanceRevision'],
           stepToken=observed_for_bad['state']['stepToken'] + 1, action=bad_action, ik='bad-task-token')
    invoke('workflowActionPropose', proposer, status=409, instance='governed-allow', delegate=delegate,
           expected=observed_for_bad['state']['instanceRevision'],
           stepToken=observed_for_bad['state']['stepToken'], action={'kind': 'signal', 'event': 'not-outgoing'},
           ik='bad-task-event')
    admin('secPolicy', key=execution_policy, value=None)
    invoke('workflowActionPropose', proposer, status=403, instance='governed-allow', delegate=delegate,
           expected=proposer_task['state']['instanceRevision'], stepToken=proposer_task['state']['stepToken'],
           action=proposer_task['proposalActions'][0], ik='propose-without-delegate-grant')
    policy(execution_policy, delegate, 'write', 'WorkflowActionExecution', where=('definition', definition))
    proposed, observed, action = propose('governed-allow', 'propose-allow')
    assert read_action(proposed['proposal'])['state'] == 'pending'
    assert read_action(proposed['proposal'], outsider, status=403) is not None
    assert invoke('workflowActionReview', proposer, status=403, proposal=proposed['proposal'],
                  expected=proposed['revision'], decision='approve', ik='self-approve-proposer') is not None
    assert invoke('workflowActionExecute', delegate, status=409, proposal=proposed['proposal'],
                  expected=proposed['revision'], ik='execute-before-review') is not None
    assert invoke('workflowSignal', delegate, status=403, definition=definition, version=version,
                  instance='governed-allow', event=action['event'], expected=observed['state']['instanceRevision'],
                  at=11, ik='direct-action-bypass') is not None
    assert invoke('workflowSignal', proposer, status=403, definition=definition, version=version,
                  instance='governed-allow', event=action['event'], expected=observed['state']['instanceRevision'],
                  at=11, ik='proposer-direct-action-bypass') is not None
    assert task('governed-allow')['state']['instanceRevision'] == observed['state']['instanceRevision']

    approved = review(proposed)
    assert approved['state'] == 'approved'
    assert invoke('workflowActionReview', delegate, status=403, proposal=proposed['proposal'],
                  expected=proposed['revision'], decision='approve', ik='self-approve-delegate') is not None
    committed = execute(approved, 'execute-allow')
    assert committed['state'] == 'committed' and committed['caseRevision'] is not None, committed
    after_commit = task('governed-allow')
    assert after_commit['state']['instanceRevision'] == committed['caseRevision'], {
        'task': after_commit, 'receipt': committed}
    assert read_action(proposed['proposal'], revision=proposed['revision'])['state'] == 'pending'
    assert read_action(proposed['proposal'])['executionRevision'] == committed['revision']

    revoked, _, _ = propose('governed-revoked', 'propose-revoked')
    revoked_approval = review(revoked)
    before = task('governed-revoked')['state']['instanceRevision']
    admin('secPolicy', key=execution_policy, value=None)
    execute_args = {'proposal': revoked_approval['proposal'],
                    'expected': revoked_approval['approvalRevision'], 'ik': 'execute-revoked'}
    invoke('workflowActionExecute', delegate, status=403, **execute_args)
    assert invoke('workflowActionExecute', delegate, status=403, **execute_args) is not None
    assert read_action(revoked_approval['proposal'])['state'] == 'approved'
    assert task('governed-revoked')['state']['instanceRevision'] == before
    policy(execution_policy, delegate, 'write', 'WorkflowActionExecution', where=('definition', definition))

    stale, _, _ = propose('governed-stale', 'propose-stale')
    stale_approval = review(stale)
    stale_case = task('governed-stale')['state']
    advanced = invoke('workflowSignal', starter, definition=definition, version=version,
                      instance='governed-stale', event=action['event'],
                      expected=stale_case['instanceRevision'], at=20, ik='advance-stale-case')
    assert advanced['outcome'] == 'applied', advanced
    moved = task('governed-stale')['state']
    stale_result = execute(stale_approval, 'execute-stale')
    assert stale_result['state'] == 'rejected' and stale_result['reason'] == 'stale-task', stale_result
    assert task('governed-stale')['state']['instanceRevision'] == moved['instanceRevision']

    approval_revoked, _, _ = propose('governed-review-revoked', 'propose-review-revoked')
    approval_revoked = review(approval_revoked)
    admin('secPolicy', key=reviewer_policy, value=None)
    no_longer_approved = execute(approval_revoked, 'execute-review-revoked')
    assert no_longer_approved['state'] == 'rejected' and no_longer_approved['reason'] == 'approval-unavailable'
    assert task('governed-review-revoked')['state']['instanceRevision'] == 1
    policy(reviewer_policy, reviewer, 'write', 'WorkflowActionApproval', where=('definition', definition))

    refused, _, _ = propose('governed-reject', 'propose-reject')
    refused = review(refused, decision='reject')
    assert refused['state'] == 'rejected' and refused['reason'] == 'review-rejected'
    assert task('governed-reject')['state']['instanceRevision'] == 1

    if mcp:
        ca, gateway_port = mcp
        node = until(leader)
        fixture = Path(__file__).parent.parent / 'interfaces/mcp/workflow-action-raft-test.mjs'
        subprocess.run(['node', fixture], check=True, timeout=30, env={
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_port + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACTION_PROPOSER': token(proposer),
            'RAFTDB_ACTION_REVIEWER': token(reviewer),
            'RAFTDB_ACTION_DELEGATE': token(delegate),
            'RAFTDB_ACTION_EVENT': action['event'],
        })

    return {
        'execute': {'op': 'workflowActionExecute', 'tenant': tenant, 'proposal': approved['proposal'],
                    'expected': approved['approvalRevision'], 'ik': 'execute-allow'},
        'read': {'op': 'workflowActionGet', 'tenant': tenant, 'proposal': proposed['proposal']},
        'receipt': committed, 'actor': token(delegate),
    }
    
