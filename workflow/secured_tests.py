"""Exercise the public workflow adapter against the running three-voter HTTPS cluster."""

import hashlib
import json
import os
import subprocess
import time
from pathlib import Path


def exercise_cases(api, submit, token, leader, *, mcp=False, ca=None, first_gateway_port=None):
    alice = token('alice')
    bob = token('bob')
    reviewer = token('reviewer')
    if mcp:
        contract = Path(__file__).parent.parent / 'interfaces/mcp/workflow-impact-contract-test.mjs'
        subprocess.run(['node', contract], check=True, timeout=30)
    def verify_mcp_state(node, mode, start_revision=None):
        if not mcp:
            return
        assert ca is not None and first_gateway_port is not None
        env = {
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{first_gateway_port+node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACCESS_TOKEN': alice,
            'RAFTDB_TEST_FOREIGN_TOKEN': bob,
        }
        env['RAFTDB_TEST_EXTERNAL_INSTANCE'] = 'external42'
        if start_revision is not None:
            env['RAFTDB_TEST_WORKFLOW_START_REVISION'] = str(start_revision)
        test = Path(__file__).parent.parent / 'interfaces/mcp/workflow-state-raft-test.mjs'
        subprocess.run(['node', test, mode], env=env, check=True, timeout=30)

    external_property = ['property', 'v1', 'approval-status']
    external_ontology_revision = None

    def finalize_external(sequence, checkpoint_time, completeness, engine='approval-engine', label='external'):
        upload_id = f'{label}{sequence}'
        scope = {'actor': 'engine-sync', 'tenant': 'A', 'engine': engine}
        submit('workflowEngineCheckpointFinalize', **scope, uploadId=upload_id,
               checkpointTime=checkpoint_time, sourceRevision=f'source-{sequence}',
               completeness=completeness, ik=f'{label}-final-{sequence}')

    def publish_external(sequence, checkpoint_time, completeness, engine='approval-engine',
                         case_definition='ExternalApproval', label='external', finalize=True):
        details = {
            'dependencies': [{
                'source': external_property, 'path': [external_property],
                'definition': case_definition, 'version': 'v1', 'step': 'review',
            }],
            'definitions': [{
                'definition': case_definition, 'version': 'v1', 'catalog': 'external-catalog',
                'ontologyVersion': 'v1', 'revision': 1, 'publicationRevision': external_ontology_revision,
                'schemaRevision': 1, 'steps': {'review': []},
            }],
            'cases': [{
                'instance': 'external42', 'definition': case_definition, 'version': 'v1',
                'instanceRevision': 1, 'dataRevision': 17, 'activeSteps': ['review'],
            }],
        }
        encoded = json.dumps(details, separators=(',', ':'), sort_keys=True)
        digest = hashlib.sha256(encoded.encode()).hexdigest()
        parts = [encoded[i:i + 96] for i in range(0, len(encoded), 96)]
        upload_id = f'{label}{sequence}'
        actor = 'engine-sync'
        scope = {'actor': actor, 'tenant': 'A', 'engine': engine}
        submit('workflowEngineDetailBegin', **scope, sequence=sequence, partCount=len(parts),
               detailDigest=digest, uploadId=upload_id, ik=f'{label}-begin-{sequence}')
        for index, part in enumerate(parts):
            submit('workflowEngineDetailPart', **scope, uploadId=upload_id, partIndex=index,
                   partData=part, ik=f'{label}-part-{sequence}-{index}')
        if finalize:
            finalize_external(sequence, checkpoint_time, completeness, engine=engine, label=label)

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
    grant('wf-definition-read', 'WorkflowDefinition', 'read')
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
    verify_mcp_state(leader, 'readable', started['revision'])

    submit('secIdentity', actor='root', subject='alice', value={
        'tenant': 'A', 'roles': ['writer', 'ontology-author', 'ontology-reviewer',
                                  'ontology-publisher', 'ontology-reader']})
    ontology = {
        'classes': [{'id': 'approval-record', 'name': 'Approval record'}],
        'properties': [{'id': 'approval-status', 'name': 'Approval status',
                        'class': 'approval-record', 'type': 'string'}],
        'relationships': [], 'rules': [],
    }
    ontology_bytes = json.dumps(ontology, separators=(',', ':')).encode()
    ontology_parts = [ontology_bytes[i:i + 96].hex() for i in range(0, len(ontology_bytes), 96)]
    ontology_sequence = 0

    def catalog_request(body):
        nonlocal ontology_sequence
        ontology_sequence += 1
        return request({**body, 'ik': f'external-impact-ontology-{ontology_sequence}'}, alice)

    catalog_request({'op': 'ontologyDraft', 'tenant': 'A', 'catalog': 'external-catalog',
                     'version': 'v1', 'draft': 'external-impact-v1',
                     'parts': len(ontology_parts), 'source': 'urn:test:external-impact-v1'})
    for index, chunk in enumerate(ontology_parts):
        catalog_request({'op': 'ontologyPart', 'tenant': 'A', 'draft': 'external-impact-v1',
                         'index': index, 'hex': chunk})
    catalog_request({'op': 'ontologyValidate', 'tenant': 'A', 'draft': 'external-impact-v1'})
    catalog_request({'op': 'ontologyReview', 'tenant': 'A', 'draft': 'external-impact-v1'})
    ontology_publication = catalog_request({'op': 'ontologyPublish', 'tenant': 'A',
                                            'draft': 'external-impact-v1'})
    external_ontology_revision = ontology_publication['publicationRevision']

    submit('secIdentity', actor='root', subject='engine-sync', value={'tenant': 'A', 'roles': ['writer']})
    grant('wf-engine-registration-read', 'WorkflowEngineRegistration', 'read')
    grant('wf-engine-checkpoint-read', 'WorkflowEngineCheckpoint', 'read')
    submit('workflowEngineRegister', actor='root', tenant='A', engine='approval-engine',
           catalog='external-catalog', subject='engine-sync', maxCheckpointAge=600000,
           ik='external-register')
    now = time.time_ns() // 1_000_000
    publish_external(1, now, 7)
    external = request({'op': 'workflowTask', 'tenant': 'A', 'instance': 'external42'}, alice)
    assert external['state']['state'] == 'review'
    assert external['checkpoint']['kind'] == 'external-engine'
    assert external['checkpoint']['sourceFreshness'] == 'current'
    assert external['checkpoint']['sourceRevision'] == 'source-1'
    assert external['actions'] == [] and external['proposalActions'] == []
    verify_mcp_state(leader, 'external-current')
    current_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                              'catalog': 'external-catalog', 'node': external_property}, alice)
    current_feed = next(item for item in current_impact['coverage']['externalCheckpoints']
                        if item['engine'] == 'approval-engine')
    assert current_feed['status'] == 'current', current_impact
    current_path = next(item for item in current_impact['paths']
                        if item.get('engine') == 'approval-engine')
    assert current_path['step'] == 'review' and current_path['checkpointStatus'] == 'current', current_path
    current_case = next(item for item in current_impact['cases']
                        if item.get('engine') == 'approval-engine' and item['instance'] == 'external42')
    assert current_case['step'] == 'review' and current_case['checkpointStatus'] == 'current', current_case

    stale_time = now - 600001
    publish_external(2, stale_time, 7, finalize=False)
    pending_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                              'catalog': 'external-catalog', 'node': external_property}, alice)
    pending_feed = next(item for item in pending_impact['coverage']['externalCheckpoints']
                        if item['engine'] == 'approval-engine')
    assert pending_feed['status'] == 'incomplete', pending_impact
    assert 'external-engine-checkpoint-incomplete' in pending_impact['coverage']['issues'], pending_impact
    assert not pending_impact['coverage']['complete'], pending_impact
    assert not any(item.get('engine') == 'approval-engine' for item in pending_impact['paths']), pending_impact
    assert not any(item.get('engine') == 'approval-engine' for item in pending_impact['cases']), pending_impact

    # Finalize the exact staged sequence as stale; retries reuse the same upload
    # and parts, and the old current checkpoint remains excluded.
    finalize_external(2, stale_time, 7)
    verify_mcp_state(leader, 'external-stale')
    stale_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                            'catalog': 'external-catalog', 'node': external_property}, alice)
    stale_feed = next(item for item in stale_impact['coverage']['externalCheckpoints']
                      if item['engine'] == 'approval-engine')
    assert stale_feed['status'] == 'stale', stale_impact
    assert 'external-engine-checkpoint-stale' in stale_impact['coverage']['issues'], stale_impact
    assert not any(item.get('engine') == 'approval-engine' for item in stale_impact['paths']), stale_impact
    assert not any(item.get('engine') == 'approval-engine' for item in stale_impact['cases']), stale_impact
    publish_external(3, time.time_ns() // 1_000_000, 3)
    verify_mcp_state(leader, 'external-incomplete')

    # A fresh, complete sequence 5 skips sequence 4 after sequence 3. The gap
    # invalidates this source snapshot rather than projecting its newer details.
    gap_time = time.time_ns() // 1_000_000
    publish_external(5, gap_time, 7)
    gap_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                          'catalog': 'external-catalog', 'node': external_property}, alice)
    gap_feed = next(item for item in gap_impact['coverage']['externalCheckpoints']
                    if item['engine'] == 'approval-engine')
    assert gap_feed['status'] == 'incomplete', gap_impact
    assert gap_feed['sequence'] == 5 and gap_feed['sourceRevision'] == 'source-5', gap_feed
    assert gap_feed['checkpointTime'] == gap_time and gap_feed['maxCheckpointAge'] == 600000, gap_feed
    assert 'external-engine-checkpoint-incomplete' in gap_impact['coverage']['issues'], gap_impact
    assert not gap_impact['coverage']['complete'], gap_impact
    assert not any(item.get('engine') == 'approval-engine' for item in gap_impact['paths']), gap_impact
    assert not any(item.get('engine') == 'approval-engine' for item in gap_impact['cases']), gap_impact
    verify_mcp_state(leader, 'external-gap')

    submit('secPolicy', actor='root', key='wf-engine-checkpoint-read', value=None)
    verify_mcp_state(leader, 'external-hidden')

    # Rebinding an engine to a new catalog must not re-label its old checkpoint.
    grant('wf-engine-checkpoint-read', 'WorkflowEngineCheckpoint', 'read')
    submit('workflowEngineRegister', actor='root', tenant='A', engine='approval-engine',
           catalog='replacement-catalog', subject='engine-sync', maxCheckpointAge=600000,
           ik='external-register-rebind')
    external_task = {'op': 'workflowTask', 'tenant': 'A', 'instance': 'external42'}
    assert request(external_task, alice, 404)['error'] == 'Workflow task unavailable'
    verify_mcp_state(leader, 'external-unavailable')

    # If two feeds match an instance but one candidate is row-masked, return unavailable
    # rather than silently selecting the candidate whose required fields remain visible.
    submit('workflowEngineRegister', actor='root', tenant='A', engine='approval-engine',
           catalog='external-catalog', subject='engine-sync', maxCheckpointAge=600000,
           ik='external-register-restore')
    submit('workflowEngineRegister', actor='root', tenant='A', engine='approval-engine-masked',
           catalog='external-catalog', subject='engine-sync', maxCheckpointAge=600000,
           ik='external-register-masked')
    publish_external(1, time.time_ns() // 1_000_000, 7, engine='approval-engine-masked',
                     case_definition='MaskedApproval', label='masked')
    submit('secPolicy', actor='root', key='external-mcp-mask-active-step', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase',
        'columns': ['activeSteps'], 'where': {'field': 'definition', 'equals': 'MaskedApproval'}})
    assert request(external_task, alice, 404)['error'] == 'Workflow task unavailable'
    verify_mcp_state(leader, 'external-ambiguous')
    submit('secPolicy', actor='root', key='external-mcp-mask-active-step', value=None)
    assert request(external_task, alice, 404)['error'] == 'Workflow task unavailable'
    assert request({**query, 'revision': started['revision'], 'at': 250}, alice)['state']['actor'] == 'alice'
    assert request({**query, 'revision': submitted['revision'], 'at': 199}, alice)['state']['state'] == 'draft'
    assert request({**query, 'revision': submitted['revision'], 'at': 200}, alice)['state']['state'] == 'review'
    request({**query, 'revision': started['revision'], 'at': 99}, alice, 404)
    stale = {**signal, 'event': 'approve', 'ik': 'orders-stale'}
    rejection = request(stale, reviewer, 409)
    assert rejection['outcome'] == 'workflow-conflict' and request(stale, reviewer, 409) == rejection

    submit('secPolicy', actor='root', key='wf-case-history', value=None)
    request({**query, 'at': 150}, alice, 404)
    verify_mcp_state(leader, 'history-denied', started['revision'])
    assert request(query, alice)['state'] == current
    grant('wf-case-history', 'WorkflowCase', 'history')
    submit('secPolicy', actor='root', key='wf-hide-author', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase', 'columns': ['actor']})
    assert 'actor' not in request({**query, 'at': 250}, alice)['state']
    assert request({**query, 'at': 250}, reviewer)['state']['actor'] == 'reviewer'
    submit('secPolicy', actor='root', key='wf-case-write', value=None)
    request(signal, reviewer, 403)
    verify_mcp_state(leader, 'write-denied')
    grant('wf-case-write', 'WorkflowCase', 'write')
    submit('secPolicy', actor='root', key='wf-definition-read', value=None)
    verify_mcp_state(leader, 'definition-hidden')
    grant('wf-definition-read', 'WorkflowDefinition', 'read')

    def verify_after_failover(new_leader):
        assert request(signal, reviewer, node=new_leader) == submitted
        assert request(query, reviewer, node=new_leader)['state'] == current
        verify_mcp_state(new_leader, 'readable', started['revision'])
        final = {**signal, 'at': 300, 'event': 'approve', 'expected': 2, 'ik': 'orders-approve'}
        receipt = request(final, reviewer, node=new_leader)
        state = request(query, reviewer, node=new_leader)['state']
        assert state['state'] == 'done' and state['terminal'] and state['dataRevision'] == receipt['revision']
        verify_mcp_state(new_leader, 'terminal')
        assert request({**query, 'tenant': 'B'}, bob, node=new_leader)['state']['instanceRevision'] == 1
        print('PASS: authenticated version-pinned workflow, tenant isolation, historical state, revocation and durable failover receipts')

    return verify_after_failover
