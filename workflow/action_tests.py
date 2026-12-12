"""Real Raft acceptance for governed signal proposals and independent review."""

import json
import os
from pathlib import Path
import subprocess
import sys


def verify_actions(request, token, leader, until, call, start, stop, stopped, mcp, definition, version,
                   decision_definition, decision_version, literal_decision_version, multi_input_decision_version,
                   default_operation_version, order_table, risk_field, review_status_field, failover_replay=False,
                   decision_evidence_only=False):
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
        roles = ['ontology-reader'] if subject == delegate else []
        admin('secIdentity', subject=subject, value={'tenant': owner, 'roles': roles})

    def policy(key, subject, action, table, *, where=None, effect='allow', columns='*'):
        value = {'effect': effect, 'action': action, 'subject': subject, 'table': table, 'columns': columns}
        if where:
            value['where'] = {'field': where[0], 'equals': where[1]}
        admin('secPolicy', key=key, value=value)

    definitions = (definition, decision_definition)
    for index, name in enumerate((proposer, delegate, reviewer)):
        for process in definitions:
            for mode in ('read', 'history'):
                policy(f'action-case-{index}-{process}-{mode}', name, mode, 'WorkflowCase',
                       where=('definition', process))
                policy(f'action-proposal-{index}-{process}-{mode}', name, mode, 'WorkflowActionProposal',
                       where=('definition', process))
                policy(f'action-definition-{index}-{process}-{mode}', name, mode, 'WorkflowDefinition',
                       where=('definition', process))
    for process in definitions:
        policy(f'action-propose-{process}', proposer, 'write', 'WorkflowActionProposal',
               where=('definition', process))
    policy('action-case-start', starter, 'write', 'WorkflowCase', where=('definition', definition))
    policy('action-case-start-decision', starter, 'write', 'WorkflowCase',
           where=('definition', decision_definition))
    reviewer_policy = 'action-approve'
    policy(reviewer_policy, reviewer, 'write', 'WorkflowActionApproval', where=('definition', definition))
    policy(f'action-approve-{decision_definition}', reviewer, 'write', 'WorkflowActionApproval',
           where=('definition', decision_definition))
    for table in ('WorkflowOperation', 'OntologyEndpointKeys'):
        for mode in ('read', 'history'):
            policy(f'action-source-{table}-{mode}', delegate, mode, table)
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])
        policy(f'action-source-review-status-{mode}', delegate, mode, order_table,
               columns=[review_status_field])
    policy('action-case-write', delegate, 'write', 'WorkflowActionCase', where=('definition', definition))
    policy('action-case-write-decision', delegate, 'write', 'WorkflowActionCase',
           where=('definition', decision_definition))
    execution_policy = 'action-execute'
    policy(execution_policy, delegate, 'write', 'WorkflowActionExecution', where=('definition', definition))
    policy('action-execute-decision', delegate, 'write', 'WorkflowActionExecution',
           where=('definition', decision_definition))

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

    # The earlier no-match fixture leaves order-1 at medium from valid time 202.
    # Restore a matching current value before testing governed decisions.
    reset_source = request({'op': 'secWrite', 'ik': 'action-source-current-reset',
                            'changes': [{'op': 'set', 'table': order_table, 'key': 'order-1', 'from': 203,
                                         'value': {'tenant': tenant, risk_field: 'high', review_status_field: 'manual'}}]},
                           token('alice'))
    assert reset_source['outcome'] == 'applied', reset_source

    if not decision_evidence_only:
        for instance in ('governed-allow', 'governed-revoked', 'governed-stale',
                         'governed-review-revoked', 'governed-reject', 'governed-mcp'):
            start_case(instance)

    def start_decision_case(instance, version=decision_version):
        started = invoke('workflowStart', starter, definition=decision_definition, version=version,
                         instance=instance, at=10, ik='start-' + instance)
        assert started['outcome'] == 'applied', started
        entered = invoke('workflowSignal', starter, definition=decision_definition, version=version,
                         instance=instance, event='enter', expected=1, at=11, ik='enter-' + instance)
        assert entered['outcome'] == 'applied', entered

    if decision_evidence_only:
        start_decision_case('governed-decision-native-multi', multi_input_decision_version)
    else:
        start_decision_case('governed-decision-native')
        start_decision_case('governed-decision-mcp')
        start_decision_case('governed-decision-mcp-no-match')
        start_decision_case('governed-decision-no-literal')
        start_decision_case('governed-decision-native-literal', literal_decision_version)
        start_decision_case('governed-decision-mcp-literal', literal_decision_version)
        start_decision_case('governed-decision-mcp-literal-no-operation', literal_decision_version)
        start_decision_case('governed-decision-native-multi', multi_input_decision_version)
        start_decision_case('governed-decision-mcp-multi', multi_input_decision_version)
        start_decision_case('governed-decision-native-default', default_operation_version)
        start_decision_case('governed-decision-native-default-literal', default_operation_version)
        start_decision_case('governed-decision-mcp-default', default_operation_version)
        start_decision_case('governed-decision-mcp-default-literal', default_operation_version)

    # A two-input action checks each binding independently. A denied entity
    # source blocks an all-entity action; replacing just that input with an
    # explicitly allowed reviewed literal preserves the other entity read.
    multi_instance = 'governed-decision-native-multi'
    multi_task = task(multi_instance, proposer)
    multi_template = multi_task['proposalActions'][0]
    assert multi_template == {
        'kind': 'advance', 'operation': 'decision-table-exact-match-v1',
        'inputNames': ['reviewStatus', 'risk'], 'literalInputs': ['reviewStatus', 'risk']
    }, multi_task
    multi_fields = {'instance': multi_instance, 'delegate': delegate,
                    'expected': multi_task['state']['instanceRevision'],
                    'stepToken': multi_task['state']['stepToken']}
    for mode in ('read', 'history'):
        policy(f'action-source-review-status-operation-{mode}', delegate, mode,
               'WorkflowOperation', where=('operation', 'review-status-source'), effect='deny')
        policy(f'action-source-review-status-{mode}', delegate, mode, order_table,
               columns=[review_status_field], effect='deny')
    invoke('workflowActionPropose', proposer, status=403, **multi_fields,
           action={**multi_template, 'values': {
               'risk': {'entity': 'order-1'}, 'reviewStatus': {'entity': 'order-1'}}},
           ik='multi-entity-review-status-denied')
    mixed_action = {**multi_template, 'values': {
        'risk': {'entity': 'order-1'}, 'reviewStatus': {'literal': 'manual'}}}
    mixed_proposal = invoke('workflowActionPropose', proposer, **multi_fields,
                            action=mixed_action, ik='multi-mixed-proposal')
    assert mixed_proposal['state'] == 'pending', mixed_proposal
    assert read_action(mixed_proposal['proposal'])['values'] == mixed_action['values']
    mixed_approval = review(mixed_proposal)
    mixed_execution = execute(mixed_approval, 'multi-mixed-execute')
    assert mixed_execution['state'] == 'committed', mixed_execution
    mixed_after = task(multi_instance)
    assert mixed_after['state']['state'] == 'ManualReview', mixed_after
    assert mixed_after['state']['decision']['inputs'] == {'risk': 'high', 'reviewStatus': 'manual'}
    assert mixed_after['state']['decision']['inputSources'] == {
        'risk': 'ontology-property', 'reviewStatus': 'caller'}
    assert mixed_after['state']['decision']['inputSource'] == 'mixed'
    if decision_evidence_only:
        mixed_decision = mixed_after['state']['decision']
        mixed_preview = invoke('workflowDecisionPreview', delegate, instance=multi_instance,
            caseRevision=mixed_after['state']['instanceRevision'], revision=mixed_execution['revision'],
            selectedRevision=mixed_decision['inputEvidence']['risk']['selectedRevision'])
        assert mixed_preview['kind'] == 'counterfactual-preview', mixed_preview
        assert mixed_preview['preview']['inputs'] == {'risk': 'high', 'reviewStatus': 'manual'}, mixed_preview
        assert set(mixed_preview['preview']['inputEvidence']) == {'risk'}, mixed_preview
        mixed_explanation = invoke('workflowDecisionExplain', delegate, instance=multi_instance,
            caseRevision=mixed_after['state']['instanceRevision'], revision=mixed_execution['revision'])
        assert mixed_explanation['reproduction'] == 'matched', mixed_explanation
        assert mixed_explanation['recorded']['inputSource'] == 'mixed', mixed_explanation
        assert mixed_explanation['recorded']['inputSources'] == {
            'risk': 'ontology-property', 'reviewStatus': 'caller'}, mixed_explanation
        assert mixed_explanation['recorded']['inputs'] == {
            'risk': 'high', 'reviewStatus': 'manual'}, mixed_explanation
        assert set(mixed_explanation['recorded']['inputEvidence']) == {'risk'}, mixed_explanation
        assert set(mixed_explanation['evidence']['inputEvidence']) == {'risk'}, mixed_explanation
        assert 'reviewStatus' not in mixed_explanation['recorded']['inputEvidence'], mixed_explanation
        assert 'reviewStatus' not in mixed_explanation['evidence']['inputEvidence'], mixed_explanation
        for mode in ('read', 'history'):
            admin('secPolicy', key=f'action-source-risk-{mode}', value=None)
        hidden_explanation = invoke('workflowDecisionExplain', delegate, status=404,
            instance=multi_instance, caseRevision=mixed_after['state']['instanceRevision'],
            revision=mixed_execution['revision'])
        assert 'recorded' not in hidden_explanation and 'evidence' not in hidden_explanation, hidden_explanation
        for mode in ('read', 'history'):
            policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])
        return {'decision_evidence': 'verified'}
    default_instance = 'governed-decision-native-default'
    default_task = task(default_instance, proposer)
    default_template = default_task['proposalActions'][0]
    assert default_template['operation'] == 'decision-table-default-v1', default_task
    default_action = {**default_template, 'values': {
        'risk': {'entity': 'order-1'}, 'reviewStatus': {'literal': 'pending'}}}
    default_fields = {'instance': default_instance, 'delegate': delegate,
        'expected': default_task['state']['instanceRevision'], 'stepToken': default_task['state']['stepToken'],
        'action': default_action}
    default_proposal = invoke('workflowActionPropose', proposer, **default_fields,
                              ik='default-profile-mixed-proposal')
    assert default_proposal['state'] == 'pending', default_proposal
    default_approval = review(default_proposal)
    default_receipt = execute(default_approval, 'default-profile-mixed-execute')
    assert default_receipt['state'] == 'committed', default_receipt
    assert execute(default_approval, 'default-profile-mixed-execute') == default_receipt
    default_after = task(default_instance)
    assert default_after['state']['state'] == 'ManualReview', default_after
    default_decision = default_after['state']['decision']
    assert default_decision['event'] == 'manual' and default_decision['inputSource'] == 'mixed', default_decision
    assert default_decision['inputSources'] == {'risk': 'ontology-property', 'reviewStatus': 'caller'}
    assert default_decision['inputs'] == {'risk': 'high', 'reviewStatus': 'pending'}
    default_preview = invoke('workflowDecisionPreview', delegate, instance=default_instance,
        caseRevision=default_after['state']['instanceRevision'], revision=default_receipt['revision'],
        selectedRevision=default_decision['inputEvidence']['risk']['selectedRevision'])
    assert default_preview['preview']['outcome'] == 'defaulted', default_preview
    assert default_preview['preview']['event'] == 'manual' and \
           default_preview['preview']['defaultTransition'] == 'manual', default_preview
    assert set(default_preview['preview']['inputEvidence']) == {'risk'}, default_preview

    literal_default_instance = 'governed-decision-native-default-literal'
    literal_default_task = task(literal_default_instance, proposer)
    literal_default_action = {**literal_default_task['proposalActions'][0], 'values': {
        'risk': {'literal': 'high'}, 'reviewStatus': {'literal': 'pending'}}}
    literal_default_proposal = invoke('workflowActionPropose', proposer, instance=literal_default_instance,
        delegate=delegate, expected=literal_default_task['state']['instanceRevision'],
        stepToken=literal_default_task['state']['stepToken'], action=literal_default_action,
        ik='default-profile-literal-proposal')
    assert literal_default_proposal['state'] == 'pending', literal_default_proposal
    literal_default_approval = review(literal_default_proposal)
    literal_default_receipt = execute(literal_default_approval, 'default-profile-literal-execute')
    assert literal_default_receipt['state'] == 'committed', literal_default_receipt
    literal_default_after = task(literal_default_instance)
    assert literal_default_after['state']['decision']['inputSource'] == 'caller'
    literal_explanation = invoke('workflowDecisionExplain', delegate, instance=literal_default_instance,
        caseRevision=literal_default_after['state']['instanceRevision'],
        revision=literal_default_receipt['revision'])
    assert literal_explanation['reproduction'] == 'defaulted', literal_explanation
    assert literal_explanation['evidence']['defaultTransition'] == 'manual', literal_explanation

    mixed_decision = mixed_after['state']['decision']
    mixed_preview = invoke('workflowDecisionPreview', delegate, instance=multi_instance,
        caseRevision=mixed_after['state']['instanceRevision'], revision=mixed_execution['revision'],
        selectedRevision=mixed_decision['inputEvidence']['risk']['selectedRevision'])
    assert mixed_preview['kind'] == 'counterfactual-preview', mixed_preview
    assert mixed_preview['preview']['inputs'] == {'risk': 'high', 'reviewStatus': 'manual'}, mixed_preview
    assert set(mixed_preview['preview']['inputEvidence']) == {'risk'}, mixed_preview
    mixed_explanation = invoke('workflowDecisionExplain', delegate, instance=multi_instance,
        caseRevision=mixed_after['state']['instanceRevision'], revision=mixed_execution['revision'])
    assert mixed_explanation['reproduction'] == 'matched', mixed_explanation
    assert mixed_explanation['recorded']['inputSource'] == 'mixed', mixed_explanation
    assert mixed_explanation['recorded']['inputSources'] == {
        'risk': 'ontology-property', 'reviewStatus': 'caller'}, mixed_explanation
    assert mixed_explanation['recorded']['inputs'] == {
        'risk': 'high', 'reviewStatus': 'manual'}, mixed_explanation
    assert set(mixed_explanation['recorded']['inputEvidence']) == {'risk'}, mixed_explanation
    assert set(mixed_explanation['evidence']['inputEvidence']) == {'risk'}, mixed_explanation
    assert 'reviewStatus' not in mixed_explanation['recorded']['inputEvidence'], mixed_explanation
    assert 'reviewStatus' not in mixed_explanation['evidence']['inputEvidence'], mixed_explanation

    # Replaying a mixed decision still requires current access to the entity
    # source. A denied source must hide the entire explanation.
    for mode in ('read', 'history'):
        admin('secPolicy', key=f'action-source-risk-{mode}', value=None)
    hidden_explanation = invoke('workflowDecisionExplain', delegate, status=404,
        instance=multi_instance, caseRevision=mixed_after['state']['instanceRevision'],
        revision=mixed_execution['revision'])
    assert 'recorded' not in hidden_explanation and 'evidence' not in hidden_explanation, hidden_explanation
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])

    for mode in ('read', 'history'):
        admin('secPolicy', key=f'action-source-review-status-operation-{mode}', value=None)
        policy(f'action-source-WorkflowOperation-{mode}', delegate, mode, 'WorkflowOperation')
        policy(f'action-source-review-status-{mode}', delegate, mode, order_table,
               columns=[review_status_field])

    # A delegate whose policy masks bindings must never see or submit a signal
    # fallback for a decision-bound task.
    hidden_binding_case = task('governed-decision-native', proposer)
    binding_read_key = f'action-definition-1-{decision_definition}-read'
    policy(binding_read_key, delegate, 'read', 'WorkflowDefinition',
           where=('definition', decision_definition), columns=['graph'])
    assert task('governed-decision-native')['proposalActions'] == []
    invoke('workflowActionPropose', proposer, status=409, instance='governed-decision-native',
           delegate=delegate, expected=hidden_binding_case['state']['instanceRevision'],
           stepToken=hidden_binding_case['state']['stepToken'],
           action={'kind': 'signal', 'event': 'approve'}, ik='hidden-binding-signal-bypass')
    policy(binding_read_key, delegate, 'read', 'WorkflowDefinition',
           where=('definition', decision_definition), columns='*')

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

    no_literal_task = task('governed-decision-no-literal', proposer)
    assert no_literal_task['proposalActions'] == [{
        'kind': 'advance', 'operation': 'decision-table-exact-match-v1', 'input': 'risk'}], no_literal_task
    no_literal_fields = {'instance': 'governed-decision-no-literal', 'delegate': delegate,
                         'expected': no_literal_task['state']['instanceRevision'],
                         'stepToken': no_literal_task['state']['stepToken']}
    invoke('workflowActionPropose', proposer, status=409, **no_literal_fields,
           action={'kind': 'advance', 'operation': 'decision-table-exact-match-v1', 'input': 'risk',
                   'literalAllowed': True, 'value': {'literal': 'high'}},
           ik='decision-action-literal-not-opted-in')
    assert task('governed-decision-no-literal')['state']['instanceRevision'] == \
           no_literal_task['state']['instanceRevision']

    # A direct decision write must not use the literal opt-in to bypass review.
    literal_instance = 'governed-decision-native-literal'
    literal_task = task(literal_instance, proposer)
    policy('action-case-unreviewed-literal', delegate, 'write', 'WorkflowCase',
           where=('definition', decision_definition))
    invoke('workflowDecision', delegate, status=409, definition=decision_definition,
           version=literal_decision_version, instance='governed-decision-native-literal',
           expected=literal_task['state']['instanceRevision'], at=12,
           values={'risk': 'high'}, ik='decision-action-literal-review-bypass')
    admin('secPolicy', key='action-case-unreviewed-literal', value=None)
    assert task('governed-decision-native-literal')['state']['instanceRevision'] == \
           literal_task['state']['instanceRevision']

    # An explicitly opted-in binding accepts reviewed caller literals without
    # granting the delegate access to the underlying ontology property.
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table,
               columns=[risk_field], effect='deny')
        policy(f'action-source-WorkflowOperation-{mode}', delegate, mode,
               'WorkflowOperation', effect='deny')
    assert literal_task['proposalActions'] == [{
        'kind': 'advance', 'operation': 'decision-table-exact-match-v1',
        'input': 'risk', 'literalAllowed': True}], literal_task
    literal_action = {**literal_task['proposalActions'][0], 'value': {'literal': 'high'}}
    literal_fields = {'instance': literal_instance, 'delegate': delegate,
                      'expected': literal_task['state']['instanceRevision'],
                      'stepToken': literal_task['state']['stepToken'], 'action': literal_action}
    literal_proposal = invoke('workflowActionPropose', proposer, **literal_fields,
                              ik='decision-action-literal-proposal')
    assert literal_proposal['state'] == 'pending', literal_proposal
    assert read_action(literal_proposal['proposal'])['value'] == {'literal': 'high'}
    literal_approval = review(literal_proposal)
    assert literal_approval['state'] == 'approved', literal_approval
    literal_receipt = execute(literal_approval, 'decision-action-literal-execute')
    assert literal_receipt['state'] == 'committed', literal_receipt
    for mode in ('read', 'history'):
        policy(f'action-source-WorkflowOperation-{mode}', delegate, mode, 'WorkflowOperation')
    literal_after = task(literal_instance)
    assert literal_after['state']['state'] == 'ManualReview', literal_after
    assert literal_after['state']['decision']['inputs'] == {'risk': 'high'}, literal_after
    assert literal_after['state']['decision']['inputSource'] == 'caller', literal_after
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])

    decision_instance = 'governed-decision-native'
    decision_task = task(decision_instance, proposer)
    assert decision_task['proposalActions'] == [{
        'kind': 'advance', 'operation': 'decision-table-exact-match-v1', 'input': 'risk'}], decision_task
    decision_fields = {'instance': decision_instance, 'delegate': delegate,
                       'expected': decision_task['state']['instanceRevision'],
                       'stepToken': decision_task['state']['stepToken']}
    invoke('workflowActionPropose', proposer, status=400, **decision_fields,
           action={**decision_task['proposalActions'][0], 'value': {'entity': 'order:1'}},
           ik='decision-action-invalid-entity-key')
    invoke('workflowActionPropose', proposer, status=400, **decision_fields,
           action={**decision_task['proposalActions'][0], 'value': {'entity': 'order-1'},
                   'unexpected': True}, ik='decision-action-unknown-field')
    assert task(decision_instance)['state']['instanceRevision'] == decision_fields['expected']
    invoke('workflowActionPropose', proposer, status=409, **decision_fields,
           action={'kind': 'signal', 'event': 'manual'}, ik='decision-action-signal-bypass')
    invoke('workflowDecision', delegate, status=403, definition=decision_definition,
           version=decision_version, instance=decision_instance,
           expected=decision_fields['expected'], values={'risk': {'entity': 'order-1'}},
           at=12, ik='direct-decision-bypass')
    invoke('workflowActionPropose', proposer, status=400, **decision_fields,
           action={**decision_task['proposalActions'][0], 'operation': 'unregistered-operation',
                   'value': {'entity': 'order-1'}}, ik='decision-action-unregistered')
    no_match_action = {**decision_task['proposalActions'][0], 'value': {'entity': 'order-2'}}
    no_match_proposal = invoke('workflowActionPropose', proposer, **decision_fields,
                               action=no_match_action, ik='decision-action-no-match')
    no_match_approval = review(no_match_proposal)
    no_match_receipt = execute(no_match_approval, 'decision-action-no-match-execute')
    assert no_match_receipt['state'] == 'rejected' and no_match_receipt['reason'] == 'action-unavailable'
    assert task(decision_instance)['state']['state'] == 'Eligibility'
    decision_task = task(decision_instance, proposer)
    decision_fields = {'instance': decision_instance, 'delegate': delegate,
                       'expected': decision_task['state']['instanceRevision'],
                       'stepToken': decision_task['state']['stepToken']}
    decision_action = {**decision_task['proposalActions'][0], 'value': {'entity': 'order-1'}}
    decision_proposal = invoke('workflowActionPropose', proposer, **decision_fields,
                               action=decision_action, ik='decision-action-proposal')
    assert decision_proposal['state'] == 'pending', decision_proposal
    assert invoke('workflowActionPropose', proposer, **decision_fields,
                  action=decision_action, ik='decision-action-proposal') == decision_proposal
    changed_key_reuse = invoke('workflowActionPropose', proposer, status=409, **decision_fields,
                               action={**decision_action, 'value': {'entity': 'order-3'}},
                               ik='decision-action-proposal')
    assert changed_key_reuse['outcome'] == 'rejected: idempotency key conflict', changed_key_reuse
    assert read_action(decision_proposal['proposal'])['value'] == {'entity': 'order-1'}
    decision_approval = review(decision_proposal)
    decision_receipt = execute(decision_approval, 'decision-action-execute')
    assert decision_receipt['state'] == 'committed', decision_receipt
    assert decision_receipt['caseRevision'] == 3, decision_receipt
    decision_after = task(decision_instance)
    assert decision_after['state']['state'] == 'ManualReview', decision_after
    assert decision_after['state']['decision']['outputs'] == {'decisionResult': 'manual'}
    start_decision_case('governed-decision-source-revoked')
    revoked_task = task('governed-decision-source-revoked', proposer)
    revoked_action = {**revoked_task['proposalActions'][0], 'value': {'entity': 'order-1'}}
    revoked_fields = {'instance': 'governed-decision-source-revoked', 'delegate': delegate,
                      'expected': revoked_task['state']['instanceRevision'],
                      'stepToken': revoked_task['state']['stepToken'], 'action': revoked_action}
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table,
               columns=[risk_field], effect='deny')
    invoke('workflowActionPropose', proposer, status=403, **revoked_fields,
           ik='decision-action-source-propose-denied')
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])
    revoked_proposal = invoke('workflowActionPropose', proposer, **revoked_fields,
                              ik='decision-action-source-revoked')
    review_fields = {'proposal': revoked_proposal['proposal'], 'expected': revoked_proposal['revision'],
                     'decision': 'approve'}
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table,
               columns=[risk_field], effect='deny')
    invoke('workflowActionReview', reviewer, status=403, **review_fields,
           ik='decision-action-source-review-denied')
    assert read_action(revoked_proposal['proposal'])['state'] == 'pending'
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])
    revoked_approval = review(revoked_proposal)
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table,
               columns=[risk_field], effect='deny')
    source_denied = invoke('workflowActionExecute', delegate, status=403,
                           proposal=revoked_approval['proposal'],
                           expected=revoked_approval['approvalRevision'],
                           ik='decision-action-source-denied')
    assert task('governed-decision-source-revoked')['state']['state'] == 'Eligibility'
    assert read_action(revoked_proposal['proposal'])['state'] == 'approved'
    for mode in ('read', 'history'):
        policy(f'action-source-risk-{mode}', delegate, mode, order_table, columns=[risk_field])
    assert invoke('workflowActionExecute', delegate,
                  proposal=decision_approval['proposal'], expected=decision_approval['approvalRevision'],
                  ik='decision-action-execute') == decision_receipt

    if mcp:
        ca, gateway_port = mcp
        node = until(leader)
        fixture = Path(__file__).parent.parent / 'interfaces/mcp/workflow-action-raft-test.mjs'
        for mode in ('read', 'history'):
            policy(f'action-source-WorkflowOperation-{mode}', delegate, mode,
                   'WorkflowOperation', effect='deny')
        subprocess.run(['node', fixture], check=True, timeout=30, env={
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_port + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACTION_PROPOSER': token(proposer),
            'RAFTDB_ACTION_REVIEWER': token(reviewer),
            'RAFTDB_ACTION_DELEGATE': token(delegate),
            'RAFTDB_ACTION_LITERAL_ONLY': '1',
            'RAFTDB_ACTION_DECISION_LITERAL_INSTANCE': 'governed-decision-mcp-literal-no-operation',
        })
        for mode in ('read', 'history'):
            policy(f'action-source-WorkflowOperation-{mode}', delegate, mode, 'WorkflowOperation')
        for mode in ('read', 'history'):
            policy(f'action-source-review-status-operation-{mode}', delegate, mode,
                   'WorkflowOperation', where=('operation', 'review-status-source'), effect='deny')
            policy(f'action-source-review-status-{mode}', delegate, mode, order_table,
                   columns=[review_status_field], effect='deny')
        subprocess.run(['node', fixture], check=True, timeout=30, env={
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_port + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACTION_PROPOSER': token(proposer),
            'RAFTDB_ACTION_REVIEWER': token(reviewer),
            'RAFTDB_ACTION_DELEGATE': token(delegate),
            'RAFTDB_ACTION_MULTI_ONLY': '1',
            'RAFTDB_ACTION_DECISION_MULTI_INSTANCE': 'governed-decision-mcp-multi',
            'RAFTDB_ACTION_DECISION_DEFAULT_INSTANCE': 'governed-decision-mcp-default',
            'RAFTDB_ACTION_DECISION_DEFAULT_LITERAL_INSTANCE': 'governed-decision-mcp-default-literal',
        })
        for mode in ('read', 'history'):
            admin('secPolicy', key=f'action-source-review-status-operation-{mode}', value=None)
            policy(f'action-source-WorkflowOperation-{mode}', delegate, mode, 'WorkflowOperation')
            policy(f'action-source-review-status-{mode}', delegate, mode, order_table,
                   columns=[review_status_field])
        completed = subprocess.run(['node', fixture], check=True, timeout=30, text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_port + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACTION_PROPOSER': token(proposer),
            'RAFTDB_ACTION_REVIEWER': token(reviewer),
            'RAFTDB_ACTION_DELEGATE': token(delegate),
            'RAFTDB_ACTION_EVENT': action['event'],
            'RAFTDB_ACTION_DECISION_INSTANCE': 'governed-decision-mcp',
            'RAFTDB_ACTION_DECISION_NOMATCH_INSTANCE': 'governed-decision-mcp-no-match',
            'RAFTDB_ACTION_DECISION_LITERAL_INSTANCE': 'governed-decision-mcp-literal',
        })
        print(completed.stdout, end='')
        print(completed.stderr, end='', file=sys.stderr)
        receipt_prefix = 'RAFTDB_ACTION_RECEIPT_BUNDLE='
        receipt_line = next((line for line in completed.stdout.splitlines()
                             if line.startswith(receipt_prefix)), None)
        assert receipt_line, 'MCP action acceptance emitted no replay receipt bundle'
        receipt_bundle = json.loads(receipt_line[len(receipt_prefix):])
        if failover_replay:
            old_leader = until(leader)
            prior_status = call(old_leader, 'status')
            prior_commit = prior_status['commit']

            def peers_applied_receipts():
                states = [call(index, 'status') for index in range(3) if index != old_leader]
                if all(state['commit'] >= prior_commit and state['applied'] >= prior_commit
                       for state in states):
                    return states
                return None

            until(peers_applied_receipts, 30)
            stop(old_leader)

            def replacement_leader():
                elected = leader()
                if elected is None or elected == old_leader:
                    return None
                state = call(elected, 'status')
                if state['role'] == 2 and state['applied'] == state['commit'] and state['commit'] >= prior_commit:
                    return elected
                return None

            replacement = until(replacement_leader, 30)
            assert replacement != old_leader, (old_leader, replacement)
            replayed = subprocess.run(['node', fixture], check=True, timeout=30, text=True,
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={
                **os.environ,
                'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_port + replacement}',
                'RAFTDB_HTTPS_CA': str(ca),
                'RAFTDB_ACTION_PROPOSER': token(proposer),
                'RAFTDB_ACTION_REVIEWER': token(reviewer),
                'RAFTDB_ACTION_DELEGATE': token(delegate),
                'RAFTDB_ACTION_FAILOVER_REPLAY': '1',
                'RAFTDB_ACTION_RECEIPT_BUNDLE': json.dumps(receipt_bundle, separators=(',', ':')),
            })
            print(replayed.stdout, end='')
            print(replayed.stderr, end='', file=sys.stderr)

    return {
        'execute': {'op': 'workflowActionExecute', 'tenant': tenant, 'proposal': approved['proposal'],
                    'expected': approved['approvalRevision'], 'ik': 'execute-allow'},
        'read': {'op': 'workflowActionGet', 'tenant': tenant, 'proposal': proposed['proposal']},
        'receipt': committed, 'actor': token(delegate),
        'decision_execute': {'op': 'workflowActionExecute', 'tenant': tenant,
                             'proposal': decision_approval['proposal'],
                             'expected': decision_approval['approvalRevision'],
                             'ik': 'decision-action-execute'},
        'decision_read': {'op': 'workflowActionGet', 'tenant': tenant,
                          'proposal': decision_proposal['proposal']},
        'decision_receipt': decision_receipt,
    }
    
