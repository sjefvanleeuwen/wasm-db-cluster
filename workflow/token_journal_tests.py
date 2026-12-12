"""Verify committed BPMN markings, immutable publication and Raft recovery."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import time


def verify_token_journal(executor, api, submit, token, leader, until, call, start, stop, mcp=None):
    fixtures = Path(__file__).parent / 'fixtures' / 'execution'
    alice = token('alice')
    submit('secIdentity', actor='root', subject='outside', value={'tenant': 'B', 'roles': ['writer']})
    outside = token('outside')
    for action in ('read', 'write', 'history'):
        for table in ('WorkflowDefinition', 'WorkflowCase', 'WorkflowOperation'):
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

    submit('secIdentity', actor='root', subject='alice', value={
        'tenant': 'A', 'roles': ['writer', 'ontology-author', 'ontology-reviewer', 'ontology-publisher']})
    ontology = {'classes': [{'id': 'order', 'name': 'Purchase Order'}, {'id': 'organization', 'name': 'Organization'},
                            {'id': 'supplier', 'name': 'Supplier'}],
                'properties': [{'id': 'order-total', 'name': 'Order total', 'class': 'order', 'type': 'number'},
            {'id': 'supplier-id', 'name': 'Supplier ID', 'class': 'order', 'type': 'string'}],
                'relationships': [], 'rules': [{'id': 'supplier-rule', 'kind': 'subclass', 'child': 'order', 'parent': 'organization'}]}
    ontology_data = json.dumps(ontology, separators=(',', ':')).encode()
    ontology_parts = [ontology_data[i:i+96].hex() for i in range(0, len(ontology_data), 96)]
    request({'op': 'ontologyDraft', 'tenant': 'A', 'catalog': 'impact-procurement', 'version': 'v1',
             'draft': 'impact-procurement-v1', 'parts': len(ontology_parts), 'source': 'urn:test:token-impact',
             'ik': 'token-impact-ontology-draft'})
    for index, chunk in enumerate(ontology_parts):
        request({'op': 'ontologyPart', 'tenant': 'A', 'draft': 'impact-procurement-v1',
                 'index': index, 'hex': chunk, 'ik': f'token-impact-ontology-part-{index}'})
    for op in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
        request({'op': op, 'tenant': 'A', 'draft': 'impact-procurement-v1', 'ik': f'token-impact-{op}'})
    schema_draft = {'tenant': 'A', 'draft': 'impact-procurement-schema-v1'}
    request({'op': 'ontologySchemaDraft', **schema_draft, 'catalog': 'impact-procurement', 'version': 'v1',
             'parts': 0, 'ik': 'token-impact-schema-draft-v1'})
    schema_preview = request({'op': 'ontologySchemaPreview', **schema_draft})
    request({'op': 'ontologySchemaApply', **schema_draft, 'base': schema_preview['base'],
             'ik': 'token-impact-schema-apply-v1'})
    registered_operation = request({'op': 'workflowOperationRegister', 'tenant': 'A',
                                    'operation': 'supplier-id-source', 'version': 'v1',
                                    'catalog': 'impact-procurement', 'ontologyVersion': 'v1',
                                    'property': 'supplier-id', 'ik': 'token-impact-operation-register'})
    assert registered_operation['outcome'] == 'applied', registered_operation
    registered_v2_operation = request({'op': 'workflowOperationRegister', 'tenant': 'A',
                                       'operation': 'supplier-id-source', 'version': 'v2',
                                       'catalog': 'impact-procurement', 'ontologyVersion': 'v1',
                                       'property': 'supplier-id', 'ik': 'token-impact-operation-register-v2'})
    assert registered_v2_operation['outcome'] == 'applied', registered_v2_operation
    def deploy(file, definition, draft, bindings=None):
        raw = subprocess.check_output([executor, '--package', str(fixtures / file), 'v1']).strip()
        package = json.loads(raw)
        if bindings is not None:
            package['bindings'] = bindings
            raw = json.dumps(package, separators=(',', ':')).encode()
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

    definition, publication = deploy('impact-parallel.bpmn', 'parallel', 'parallel-package', {
        'ontology': {'catalog': 'impact-procurement', 'version': 'v1'},
        'tasks': [{'element': 'approve', 'rule': 'supplier-rule',
                   'inputs': {'approveTotal': {'property': 'order-total', 'type': 'number'},
                              'approveSupplierIdInput': {'property': 'supplier-id', 'type': 'string',
                                             'sourceOperation': {'operation': 'supplier-id-source', 'version': 'v1'}},
                              'approveSupplierCodeInput': {'property': 'supplier-id', 'type': 'string',
                                             'sourceOperation': {'operation': 'supplier-id-source', 'version': 'v1'}}},
                   'outputs': {}},
                  {'element': 'check', 'rule': 'supplier-rule',
                   'inputs': {'checkTotal': {'property': 'order-total', 'type': 'number'},
                              'checkSupplierIdInput': {'property': 'supplier-id', 'type': 'string',
                                             'sourceOperation': {'operation': 'supplier-id-source', 'version': 'v1'}},
                              'checkSupplierCodeInput': {'property': 'supplier-id', 'type': 'string',
                                             'sourceOperation': {'operation': 'supplier-id-source', 'version': 'v1'}}},
                   'outputs': {}}]})
    operation_definition = dict(definition)
    reach_definition, _ = deploy('impact-reachability.bpmn', 'impactReachability',
                                'impact-reach-package', {
        'ontology': {'catalog': 'impact-procurement', 'version': 'v1'},
        'tasks': [{'element': 'approve', 'rule': 'supplier-rule',
                   'inputs': {'orderTotalInput': {'property': 'order-total', 'type': 'number'}},
                   'outputs': {}}]})
    cycle_definition, _ = deploy('impact-cycle.bpmn', 'impactCycle', 'impact-cycle-package', {
        'ontology': {'catalog': 'impact-procurement', 'version': 'v1'},
        'tasks': [{'element': 'approve', 'rule': 'supplier-rule',
                   'inputs': {'orderTotalInput': {'property': 'order-total', 'type': 'number'}},
                   'outputs': {}}]})
    subprocess_definition, _ = deploy('impact-subprocess.bpmn', 'impactSubprocess',
                                       'impact-subprocess-package', {
        'ontology': {'catalog': 'impact-procurement', 'version': 'v1'},
        'tasks': [{'element': 'innerReview', 'rule': 'supplier-rule', 'inputs': {}, 'outputs': {}},
                  {'element': 'approve', 'rule': 'supplier-rule',
                   'inputs': {'orderTotalInput': {'property': 'order-total', 'type': 'number'}},
                   'outputs': {}}]})
    race_definition, _ = deploy('event-based.bpmn', 'eventRace', 'event-package')
    timer_definition, _ = deploy('timer.bpmn', 'timerRace', 'timer-package')
    correlation_definition, _ = deploy('correlation.bpmn', 'correlatedOrder', 'correlation-package')
    boundary_definition, _ = deploy('boundary.bpmn', 'boundaryReview', 'boundary-package')
    boundary_correlation, _ = deploy('boundary-correlation.bpmn', 'correlatedBoundary', 'boundary-message-package')
    receive_definition, _ = deploy('boundary-receive.bpmn', 'boundaryReceive', 'boundary-receive-package')
    embedded_definition, _ = deploy('subprocess.bpmn', 'embeddedReview', 'embedded-package')
    scoped_data_definition, _ = deploy('subprocess-data.bpmn', 'scopedAssessment', 'scoped-data-package')
    quote_definition, _ = deploy('choreography-reply-retry.bpmn', 'quoteRetry', 'quote-retry-package')
    graph = {'id': 'parallel', 'version': 'v1', 'initial': 'done', 'steps': {'done': {}}}
    collision = {'op': 'workflowPublish', 'tenant': 'A', 'ik': 'token-compact-collision', 'graph': graph}
    assert request(collision, 409)['outcome'] == 'workflow-conflict'
    assert request({'op': 'workflowDefinition', **definition}) == publication

    pin = {**definition, 'instance': 'parallel-case'}
    query = {'op': 'workflowState', 'tenant': 'A', 'instance': pin['instance']}
    original_data = {'quantity': 125.5, 'verified': True, 'reference': 'order-42',
                     'orderTotal': 125.5, 'supplierId': 'supplier-42', 'supplierCode': 'SUP-42'}
    begun = {'op': 'workflowTokenStart', **pin, 'at': 100, 'ik': 'token-start', 'values': original_data}
    request(begun, 403, outside)
    started = request(begun)
    assert request(begun) == started
    active = request(query)['state']
    assert active['programFingerprint'] == publication['program']['fingerprint']
    assert active['state'] == 'waiting' and active['dataRevision'] == started['revision']
    assert active['data'] == original_data
    assert [task['element'] for task in active['work']] == ['approve', 'check']
    pre_start_operation_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                                          'catalog': 'impact-procurement',
                                          'node': ['operation', 'v1', 'supplier-id-source'],
                                          'revision': publication['revision']})
    assert pre_start_operation_impact['freshness']['status'] == 'historical'
    assert pre_start_operation_impact['dataRevision'] == publication['revision']
    assert pre_start_operation_impact['paths'] and not pre_start_operation_impact['cases'], \
        pre_start_operation_impact
    assert pre_start_operation_impact['coverage']['externalEngines'] == 'not-applicable'
    operation_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                'node': ['operation', 'v1', 'supplier-id-source']})
    assert operation_impact['root'] == ['operation', 'v1', 'supplier-id-source'], operation_impact
    assert operation_impact['dataRevision'] == operation_impact['checkpoint']['revision']
    assert operation_impact['freshness']['status'] == 'current'
    assert operation_impact['checkpoint']['revision'] == operation_impact['freshness']['checkpointRevision']
    operation_paths = [path for path in operation_impact['paths']
                       if path['nodes'][-1] == ['definition', 'v1', 'parallel']]
    assert {path['step'] for path in operation_paths} == {'approve', 'check'}, operation_paths
    assert len(operation_paths) == 2, operation_paths
    assert all(path['nodes'] == [['operation', 'v1', 'supplier-id-source'],
                                 ['definition', 'v1', 'parallel']] and
               path['definitionRevision'] == publication['revision'] for path in operation_paths), operation_paths
    operation_case = next(item for item in operation_impact['cases'] if item['instance'] == pin['instance'])
    assert operation_case['position'] == 'at-affected-step', operation_case
    assert operation_case['eventRevision'] == started['revision'], (operation_case, started)
    assert operation_case['activeStepReachability'] == [
        {'element': 'approve', 'status': 'at-affected-step'},
        {'element': 'check', 'status': 'at-affected-step'}], operation_case
    assert not operation_impact['coverage']['complete'] and \
        'unregistered-binding' in operation_impact['coverage']['issues'], operation_impact['coverage']
    operation_v2_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                                   'catalog': 'impact-procurement',
                                   'node': ['operation', 'v2', 'supplier-id-source']})
    assert operation_v2_impact['root'] == ['operation', 'v2', 'supplier-id-source']
    assert not operation_v2_impact['paths'] and not operation_v2_impact['cases'], operation_v2_impact
    historical_operation_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                                           'catalog': 'impact-procurement',
                                           'node': ['operation', 'v1', 'supplier-id-source'],
                                           'revision': started['revision']})
    assert historical_operation_impact['freshness']['status'] == 'historical'
    assert historical_operation_impact['dataRevision'] == started['revision']
    assert historical_operation_impact['checkpoint']['revision'] >= started['revision']
    assert any(item['instance'] == pin['instance'] and item['position'] == 'at-affected-step'
               for item in historical_operation_impact['cases']), historical_operation_impact['cases']
    request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
             'node': ['operation', 'v1', 'supplier-id-source'],
             'revision': registered_operation['revision'] - 1}, 404)
    bounded_operation_impact = request({'op': 'workflowImpact', 'tenant': 'A',
                                        'catalog': 'impact-procurement',
                                        'node': ['operation', 'v1', 'supplier-id-source'], 'limit': 1})
    assert len(bounded_operation_impact['paths']) == 1, bounded_operation_impact
    assert 'path-limit' in bounded_operation_impact['coverage']['issues'], bounded_operation_impact['coverage']
    submit('secPolicy', actor='root', key='token-impact-hide-operation', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice',
        'table': 'WorkflowOperation', 'columns': '*'})
    request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
             'node': ['operation', 'v1', 'supplier-id-source']}, 404)
    submit('secPolicy', actor='root', key='token-impact-hide-operation', value=None)
    impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                      'node': ['property', 'v1', 'order-total']})
    assert any(path.get('step') == 'approve' and path['nodes'][-1] ==
               ['definition', 'v1', 'parallel'] for path in impact['paths']), impact
    class_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['class', 'v1', 'order']})
    parallel_approval_paths = [
        path for path in class_impact['paths']
        if path.get('step') == 'approve' and path['nodes'][-1] == ['definition', 'v1', 'parallel']
    ]
    assert len(parallel_approval_paths) == 3, parallel_approval_paths
    assert {tuple(path['nodes'][-2]) for path in parallel_approval_paths} == {
        ('property', 'v1', 'order-total'), ('property', 'v1', 'supplier-id'),
        ('rule', 'v1', 'supplier-rule')
    }, parallel_approval_paths
    bounded_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                              'node': ['class', 'v1', 'order'], 'limit': 1})
    assert len(bounded_impact['paths']) == 1, bounded_impact['paths']
    assert 'path-limit' in bounded_impact['coverage']['issues'], bounded_impact['coverage']
    bounded_case = next(item for item in bounded_impact['cases'] if item['instance'] == pin['instance'])
    bounded_reachability = {
        item['element']: item['status'] for item in bounded_case['activeStepReachability']
    }
    assert bounded_reachability == {
        'approve': 'at-affected-step', 'check': 'at-affected-step'
    }, bounded_case
    rule_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                           'node': ['rule', 'v1', 'supplier-rule']})
    assert any(path.get('step') == 'approve' for path in rule_impact['paths']), rule_impact
    affected = next(item for item in impact['cases'] if item['instance'] == pin['instance'])
    assert affected['activeSteps'] == ['approve', 'check'], affected
    assert affected['position'] == 'at-affected-step' and affected['reachability'] == 'resolved', affected
    assert 'unregistered-binding' in impact['coverage']['issues'], impact['coverage']
    assert impact['freshness']['status'] == 'current'
    historical_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                 'node': ['property', 'v1', 'order-total'],
                                 'revision': started['revision'], 'at': 100})
    historical_case = next(item for item in historical_impact['cases'] if item['instance'] == pin['instance'])
    assert historical_impact['freshness']['status'] == 'historical'
    assert historical_case['activeSteps'] == ['approve', 'check'], historical_case
    submit('secPolicy', actor='root', key='token-impact-hide-state', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase', 'columns': ['state']})
    masked = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                      'node': ['property', 'v1', 'order-total']})
    assert not any(item['instance'] == pin['instance'] for item in masked['cases']), masked
    submit('secPolicy', actor='root', key='token-impact-hide-state', value=None)
    request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
             'node': ['property', 'v1', 'order-total']}, 403, outside)

    reach_pin = {**reach_definition, 'instance': 'impact-reach-case'}
    request({'op': 'workflowTokenStart', **reach_pin, 'at': 100, 'ik': 'impact-reach-start', 'values': {'orderTotal': 125.5}})
    reach_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total']})
    reach_case = next(item for item in reach_impact['cases'] if item['instance'] == reach_pin['instance'])
    reachability = {item['element']: item['status'] for item in reach_case['activeStepReachability']}
    assert reachability == {'review': 'can-reach-affected-step',
                            'archive': 'cannot-reach-affected-step'}, reach_case
    assert reach_case['position'] == 'can-reach-affected-step', reach_case
    cycle_pin = {**cycle_definition, 'instance': 'impact-cycle-case'}
    request({'op': 'workflowTokenStart', **cycle_pin, 'at': 100, 'ik': 'impact-cycle-start', 'values': {'orderTotal': 125.5}})
    conditional = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total'], 'caseDepth': 8})
    conditional_case = next(item for item in conditional['cases'] if item['instance'] == cycle_pin['instance'])
    assert conditional_case['activeStepReachability'] == [{'element': 'review', 'status': 'unknown'}], conditional_case
    assert 'token-case-reachability-unknown' in conditional['coverage']['issues'], conditional['coverage']
    bounded = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                       'node': ['property', 'v1', 'order-total'], 'caseDepth': 1})
    cycle_case = next(item for item in bounded['cases'] if item['instance'] == cycle_pin['instance'])
    assert cycle_case['activeStepReachability'] == [{'element': 'review', 'status': 'unknown'}], cycle_case
    assert 'token-case-traversal-limit' in bounded['coverage']['issues'], bounded['coverage']

    subprocess_pin = {**subprocess_definition, 'instance': 'impact-subprocess-case'}
    subprocess_started = request({'op': 'workflowTokenStart', **subprocess_pin,
                                  'at': 100, 'ik': 'impact-subprocess-start', 'values': {'orderTotal': 125.5}})
    subprocess_query = {'op': 'workflowState', 'tenant': 'A', 'instance': subprocess_pin['instance']}
    parent_wait = request(subprocess_query)['state']
    assert [task['element'] for task in parent_wait['work']] == ['screen'], parent_wait
    parent_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                             'node': ['rule', 'v1', 'supplier-rule']})
    parent_case = next(item for item in parent_impact['cases'] if item['instance'] == subprocess_pin['instance'])
    assert parent_case['activeStepReachability'] == [
        {'element': 'screen', 'status': 'can-reach-affected-step'}], parent_case
    screen = parent_wait['work'][0]
    # Token mutations use the case instanceRevision, not its global dataRevision fence.
    parent_checkpoint = request(subprocess_query)['state']
    request({'op': 'workflowTokenComplete', **subprocess_pin, 'at': 200, 'expected': parent_checkpoint['instanceRevision'],
             'activation': screen['activation'], 'ik': 'impact-subprocess-enter', 'values': {}})
    child_wait = request(subprocess_query)['state']
    assert [task['element'] for task in child_wait['work']] == ['innerReview'], child_wait
    child_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total']})
    child_case = next(item for item in child_impact['cases'] if item['instance'] == subprocess_pin['instance'])
    assert child_case['activeStepReachability'] == [
        {'element': 'innerReview', 'status': 'can-reach-affected-step'}], child_case
    nested_bounded = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                              'node': ['property', 'v1', 'order-total'], 'caseDepth': 1})
    nested_case = next(item for item in nested_bounded['cases']
                       if item['instance'] == subprocess_pin['instance'])
    assert nested_case['activeStepReachability'] == [{'element': 'innerReview', 'status': 'unknown'}], nested_case
    assert 'token-case-traversal-limit' in nested_bounded['coverage']['issues'], nested_bounded['coverage']

    submit('secIdentity', actor='root', subject='impact-engine-admin',
           value={'tenant': 'A', 'roles': ['security-admin']})
    submit('secIdentity', actor='root', subject='impact-engine-feed',
           value={'tenant': 'A', 'roles': ['workflow-engine']})
    uuid_tenant = '123e4567-e89b-12d3-a456-426614174000'
    submit('secIdentity', actor='root', subject='impact-uuid-engine-admin',
           value={'tenant': uuid_tenant, 'roles': ['security-admin']})
    submit('secIdentity', actor='root', subject='impact-uuid-engine-feed',
           value={'tenant': uuid_tenant, 'roles': ['workflow-engine']})
    engine_admin = token('impact-engine-admin')
    engine_feed = token('impact-engine-feed')
    uuid_engine_admin = token('impact-uuid-engine-admin')
    uuid_engine_feed = token('impact-uuid-engine-feed')
    for table in ('WorkflowEngineRegistration', 'WorkflowEngineCheckpoint'):
        for action in ('read', 'history'):
            submit('secPolicy', actor='root', key=f'impact-feed-{table}-{action}', value={
                'effect': 'allow', 'action': action, 'role': 'writer', 'table': table, 'columns': '*'})

    def register_engine(engine, max_age=100, catalog='impact-procurement', tenant='A', admin=None, subject='impact-engine-feed'):
        return request({'op': 'workflowEngineRegister', 'tenant': tenant, 'engine': engine,
                        'catalog': catalog, 'subject': subject,
                        'maxCheckpointAge': max_age, 'ik': f'impact-engine-register-{engine}'},
                       actor=admin or engine_admin)

    external_steps = {
        'start': ['route0'], 'route64': ['checkSupplier'],
        'checkSupplier': ['approve'], 'approve': [], 'archive': []
    }
    for route_index in range(64):
        external_steps[f'route{route_index}'] = [f'route{route_index + 1}']
    external_details = {
        'dependencies': [{
            'source': ['property', 'v1', 'order-total'],
            'path': [['property', 'v1', 'order-total']],
            'definition': 'ExternalApproval', 'version': 'v1', 'step': 'checkSupplier'
        }],
        'definitions': [{
            'definition': 'ExternalApproval', 'version': 'v1', 'revision': 7,
            'catalog': 'impact-procurement', 'ontologyVersion': 'v1',
            'publicationRevision': 3, 'schemaRevision': 3,
            'steps': external_steps
        }],
        'cases': [
            {'instance': 'external-case-1', 'definition': 'ExternalApproval', 'version': 'v1',
             'instanceRevision': 12, 'dataRevision': 9, 'activeSteps': ['start']},
            {'instance': 'external-case-waiting', 'definition': 'ExternalApproval', 'version': 'v1',
             'instanceRevision': 13, 'dataRevision': 10, 'activeSteps': ['checkSupplier']},
            {'instance': 'external-case-mixed', 'definition': 'ExternalApproval', 'version': 'v1',
             'instanceRevision': 15, 'dataRevision': 12, 'activeSteps': ['checkSupplier', 'start']},
            {'instance': 'external-case-safe', 'definition': 'ExternalApproval', 'version': 'v1',
             'instanceRevision': 14, 'dataRevision': 11, 'activeSteps': ['archive']}
        ]
    }

    profile_actor = 'a' * 64
    profile_tenant = '123e4567-e89b-12d3-a456-426614174000'
    profile_engine = '123e4567-e89b-12d3-a456-426614174001'
    profile_upload = '123e4567-e89b-12d3-a456-426614174002'
    profile_digest = 'd' * 64
    begin_profile = {'op': 'workflowEngineDetailBegin', 'actor': profile_actor,
                     'tenant': profile_tenant, 'engine': profile_engine,
                     'uploadId': profile_upload, 'sequence': 9007199254740991,
                     'partCount': 128, 'detailDigest': profile_digest, 'ik': 'k' * 64}
    part_profile = {'op': 'workflowEngineDetailPart', 'actor': profile_actor,
                    'tenant': profile_tenant, 'engine': profile_engine,
                    'uploadId': profile_upload, 'partIndex': 127,
                    'partData': '\\' * 96, 'ik': 'k' * 24}
    finalize_profile = {'op': 'workflowEngineCheckpointFinalize', 'actor': profile_actor,
                        'tenant': profile_tenant, 'engine': profile_engine,
                        'uploadId': profile_upload, 'checkpointTime': 9007199254740991,
                        'sourceRevision': 'r' * 40, 'completeness': 7, 'ik': 'k' * 32}
    for wire_profile in (begin_profile, part_profile, finalize_profile):
        assert len(json.dumps(wire_profile, separators=(',', ':')).encode()) <= 512

    detail_upload_number = 0
    detail_upload_ids = {}
    detail_finalized_digests = {}

    def engine_checkpoint(engine, sequence, checkpoint_time, *,
                          dependencies_complete=True, definitions_complete=True, cases_complete=True,
                          details=None, catalog='impact-procurement', key=None, expected_status=200,
                          part_order=None, omit_part=None, duplicate_part=False, source_revision=None,
                          upload_id=None, tenant='A', feed=None):
        nonlocal detail_upload_number
        detail_upload_number += 1
        upload_number = detail_upload_number
        upload_id = upload_id or detail_upload_ids.get((engine, sequence)) or f'u{upload_number:05d}'
        feed = feed or engine_feed
        detail_upload_ids[(engine, sequence)] = upload_id
        details = details if details is not None else {'dependencies': [], 'definitions': [], 'cases': []}
        encoded = json.dumps(details, sort_keys=True, separators=(',', ':'))
        assert len(encoded.encode()) <= 96 * 128
        digest = hashlib.sha256(encoded.encode()).hexdigest()
        chunks = [encoded[i:i+96] for i in range(0, len(encoded), 96)]
        finalize_body = {'op': 'workflowEngineCheckpointFinalize', 'tenant': tenant, 'engine': engine,
                         'uploadId': upload_id, 'checkpointTime': checkpoint_time,
                         'sourceRevision': source_revision or f'{engine}-revision-{sequence}',
                         'completeness': (int(dependencies_complete) | (int(definitions_complete) << 1) |
                                          (int(cases_complete) << 2)),
                         'ik': key or f'fin{upload_number:05d}'}
        finalized_key = (engine, sequence)
        if detail_finalized_digests.get(finalized_key) == digest:
            return request(finalize_body, expected_status, actor=feed)
        begin = {'op': 'workflowEngineDetailBegin', 'tenant': tenant, 'engine': engine,
                 'uploadId': upload_id, 'sequence': sequence, 'partCount': len(chunks),
                 'detailDigest': digest, 'ik': f'bgn{upload_number:05d}'}
        if expected_status == 409:
            return request(begin, 409, actor=feed)
        request(begin, 200, actor=feed)
        order = part_order if part_order is not None else list(range(len(chunks)))
        for index in order:
            if index == omit_part:
                continue
            part = {'op': 'workflowEngineDetailPart', 'tenant': tenant, 'engine': engine,
                    'uploadId': upload_id, 'partIndex': index, 'partData': chunks[index],
                    'ik': f'p{upload_number:05d}{index:02d}'}
            request(part, 200, actor=feed)
            if duplicate_part and index == order[0]:
                request(part, 200, actor=feed)
        result = request(finalize_body, expected_status, actor=feed)
        if result.get('outcome') == 'applied':
            detail_finalized_digests[finalized_key] = digest
        return result

    absent_registration = register_engine('impact-absent')
    assert request({'op': 'workflowEngineRegister', 'tenant': 'A', 'engine': 'impact-denied',
                    'catalog': 'impact-procurement', 'subject': 'alice', 'maxCheckpointAge': 100,
                    'ik': 'impact-engine-denied-registration'}, 403)['outcome'] == 'rejected: authorization denied'
    fresh_registration = register_engine('impact-fresh')
    register_engine('impact-legacy')
    legacy_submission = request({'op': 'workflowEngineCheckpoint', 'tenant': 'A', 'engine': 'impact-legacy',
                                 'catalog': 'impact-procurement', 'sequence': 1, 'checkpointTime': 200,
                                 'sourceRevision': 'legacy-source-r1', 'dependenciesComplete': True,
                                 'definitionsComplete': True, 'casesComplete': True, 'dependencyCount': 3,
                                 'definitionCount': 2, 'caseCount': 4, 'detailDigest': '0' * 64,
                                 'ik': 'impact-engine-checkpoint-legacy'}, actor=engine_feed)
    overflow = request({'op': 'workflowEngineDetailPart', 'tenant': 'A', 'engine': 'impact-fresh',
                         'uploadId': 'overflow-part-1', 'partIndex': 0, 'partData': 'x' * 97,
                         'ik': 'overflow-part-1'}, 400, actor=engine_feed)
    raw_control = request({'op': 'workflowEngineDetailPart', 'tenant': 'A',
                             'engine': 'impact-fresh', 'uploadId': 'raw-control-1',
                             'partIndex': 0, 'partData': '\x00', 'ik': 'raw-control-1'},
                            400, actor=engine_feed)
    encoded_details = json.dumps(external_details, sort_keys=True, separators=(',', ':'))
    detail_chunks = [encoded_details[i:i+96] for i in range(0, len(encoded_details), 96)]
    interrupted = engine_checkpoint('impact-fresh', 1, 200, details=external_details,
                                    omit_part=len(detail_chunks) - 1, expected_status=400)
    pending_feed = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total'], 'at': 300})
    assert next(item for item in pending_feed['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-fresh')['status'] == 'incomplete'
    assert not any(item.get('instance', '').startswith('external-case-')
                   for item in pending_feed['cases']), pending_feed
    fresh_checkpoint = engine_checkpoint('impact-fresh', 1, 200, details=external_details,
                                         part_order=list(reversed(range(len(detail_chunks)))),
                                         duplicate_part=True)
    conflict_part = request({'op': 'workflowEngineDetailPart', 'tenant': 'A', 'engine': 'impact-fresh',
                             'uploadId': detail_upload_ids[('impact-fresh', 1)], 'partIndex': 0,
                             'partData': 'z' + detail_chunks[0][1:], 'ik': 'conflict-part-1'},
                            409, actor=engine_feed)
    assert conflict_part['outcome'] == 'workflow-conflict', conflict_part
    current_feed = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total'], 'at': 300, 'caseDepth': 128})
    absent_feed = next(item for item in current_feed['coverage']['externalCheckpoints']
                       if item['engine'] == 'impact-absent')
    assert absent_feed['status'] == 'absent', absent_feed
    fresh_feed = next(item for item in current_feed['coverage']['externalCheckpoints']
                      if item['engine'] == 'impact-fresh')
    assert fresh_feed['status'] == 'current' and fresh_feed['sequence'] == 1, fresh_feed
    legacy_feed = next(item for item in current_feed['coverage']['externalCheckpoints']
                       if item['engine'] == 'impact-legacy')
    assert legacy_feed['status'] == 'incomplete', legacy_feed
    assert not {'dependencyCount', 'definitionCount', 'caseCount'} & legacy_feed.keys(), legacy_feed
    assert not any(item.get('engine') == 'impact-fresh' and item.get('status') == 'unavailable'
                   for item in current_feed['coverage']['externalCheckpoints']), current_feed
    external_path = next(item for item in current_feed['paths'] if item.get('engine') == 'impact-fresh')
    assert external_path['status'] == 'resolved' and external_path['step'] == 'checkSupplier', external_path
    assert external_path['checkpointSequence'] == fresh_feed['sequence'] == 1, external_path
    assert external_path['checkpointTime'] == fresh_feed['checkpointTime'] == 200, external_path
    assert external_path['checkpointStatus'] == fresh_feed['status'] == 'current', external_path
    external_case = next(item for item in current_feed['cases'] if item.get('instance') == 'external-case-1')
    assert external_case['position'] == 'can-reach-affected-step', external_case
    assert external_case['migrationStatus'] == 'may-reach-affected-step', external_case
    bounded_external = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                'node': ['property', 'v1', 'order-total'], 'at': 300, 'caseDepth': 64})
    bounded_external_case = next(item for item in bounded_external['cases']
                                 if item.get('instance') == 'external-case-1')
    assert bounded_external_case['position'] == 'unknown', bounded_external_case
    assert bounded_external_case['reachability'] == 'partial', bounded_external_case
    assert bounded_external_case['migrationStatus'] == 'unknown', bounded_external_case
    assert not bounded_external['coverage']['complete'], bounded_external['coverage']
    assert ('external-case-reachability-incomplete' in
            bounded_external['coverage']['issues']), bounded_external['coverage']
    assert ('external-impact-result-limit' not in
            bounded_external['coverage']['issues']), bounded_external['coverage']
    mixed_external_case = next(item for item in bounded_external['cases']
                               if item.get('instance') == 'external-case-mixed')
    assert mixed_external_case['position'] == 'at-affected-step', mixed_external_case
    assert mixed_external_case['reachability'] == 'partial', mixed_external_case
    assert mixed_external_case['migrationStatus'] == 'waiting-at-affected-step', mixed_external_case
    assert mixed_external_case['activeStepReachability'] == [
        {'element': 'checkSupplier', 'status': 'at-affected-step'},
        {'element': 'start', 'status': 'unknown'}
    ], mixed_external_case
    assert external_case['engineSourceRevision'] == 'impact-fresh-revision-1', external_case
    assert external_case['checkpointSequence'] == fresh_feed['sequence'] == 1, external_case
    assert external_case['engineCheckpointTime'] == fresh_feed['checkpointTime'] == 200, external_case
    assert external_case['checkpointStatus'] == fresh_feed['status'] == 'current', external_case
    assert external_case['sourceDataRevision'] == 9, external_case
    assert external_case['activeStepReachability'] == [
        {'element': 'start', 'status': 'can-reach-affected-step'}], external_case
    waiting = next(item for item in current_feed['cases'] if item.get('instance') == 'external-case-waiting')
    assert waiting['migrationStatus'] == 'waiting-at-affected-step', waiting
    safe = next(item for item in current_feed['cases'] if item.get('instance') == 'external-case-safe')
    assert safe['migrationStatus'] == 'safe-on-pinned-version', safe
    max_definitions = []
    for index in range(48):
        definition = f'D{index:03d}' + 'X' * 44
        step = f'S{index:03d}' + 'Y' * 44
        max_definitions.append({'definition': definition, 'version': 'v1', 'revision': 1,
                                'catalog': 'impact-procurement', 'ontologyVersion': 'v1',
                                'publicationRevision': 1, 'schemaRevision': 1,
                                'steps': {step: []}})
    max_detail = {'dependencies': [], 'definitions': max_definitions, 'cases': []}
    max_encoded = json.dumps(max_detail, sort_keys=True, separators=(',', ':'))
    assert len(max_encoded.encode()) == 12286, len(max_encoded.encode())
    register_engine('impact-max-bound')
    max_checkpoint = engine_checkpoint('impact-max-bound', 1, 200, details=max_detail,
                                       source_revision='max-bound-1')
    assert max_checkpoint['outcome'] == 'applied', max_checkpoint
    max_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                          'node': ['property', 'v1', 'order-total'], 'at': 200})
    assert next(item for item in max_report['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-max-bound')['status'] == 'current'
    max_catalog = '123e4567-e89b-12d3-a456-426614174000'
    max_engine = '123e4567-e89b-12d3-a456-426614174001'
    max_source_revision = '0123456789abcdef0123456789abcdef01234567'
    assert len(max_catalog) == 36 and len(max_engine) == 36 and len(max_source_revision) == 40
    register_engine(max_engine, catalog=max_catalog)
    maximum_finalize = engine_checkpoint(max_engine, 1, 200,
                                         details={'dependencies': [], 'definitions': [], 'cases': []},
                                         catalog=max_catalog,
                                         source_revision=max_source_revision,
                                         key='f' * 32,
                                         upload_id='123e4567-e89b-12d3-a456-426614174002')
    assert maximum_finalize['outcome'] == 'applied', maximum_finalize
    uuid_catalog = '123e4567-e89b-12d3-a456-426614174003'
    uuid_engine = '123e4567-e89b-12d3-a456-426614174004'
    register_engine(uuid_engine, catalog=uuid_catalog, tenant=uuid_tenant, admin=uuid_engine_admin, subject='impact-uuid-engine-feed')
    uuid_checkpoint = engine_checkpoint(uuid_engine, 1, 200,
                                        details={'dependencies': [], 'definitions': [], 'cases': []},
                                        catalog=uuid_catalog, tenant=uuid_tenant,
                                        feed=uuid_engine_feed,
                                        source_revision=max_source_revision,
                                        upload_id='123e4567-e89b-12d3-a456-426614174005')
    assert uuid_checkpoint['outcome'] == 'applied', uuid_checkpoint
    stale_feed_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                 'node': ['property', 'v1', 'order-total'], 'at': 301})
    assert next(item for item in stale_feed_report['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-fresh')['status'] == 'stale'
    before_feed = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                           'node': ['property', 'v1', 'order-total'], 'at': 300,
                           'revision': fresh_registration['revision']})
    assert next(item for item in before_feed['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-fresh')['status'] == 'absent'
    assert engine_checkpoint('impact-fresh', 1, 200, details=external_details,
                             key='fresh-replay-1')['outcome'] == 'applied'
    altered_details = {**external_details, 'cases': [{**external_details['cases'][0], 'instance': 'altered'}]}
    assert engine_checkpoint('impact-fresh', 1, 200, details=altered_details,
                             key='altered-1',
                             expected_status=409)['outcome'] == 'workflow-conflict'
    after_conflict = request({'op': 'workflowImpact', 'tenant': 'A',
                              'catalog': 'impact-procurement',
                              'node': ['property', 'v1', 'order-total'], 'at': 200})
    after_conflict_feed = next(item for item in after_conflict['coverage']['externalCheckpoints']
                               if item['engine'] == 'impact-fresh')
    assert after_conflict_feed['status'] == 'current' and after_conflict_feed[
        'sourceRevision'] == 'impact-fresh-revision-1', after_conflict_feed
    assert any(item.get('instance') == 'external-case-1'
               for item in after_conflict['cases']), after_conflict
    pending_newer = engine_checkpoint('impact-fresh', 2, 250, details=external_details,
                                        omit_part=len(detail_chunks) - 1, expected_status=400)
    pending_newer_report = request({'op': 'workflowImpact', 'tenant': 'A',
                                    'catalog': 'impact-procurement',
                                    'node': ['property', 'v1', 'order-total'], 'at': 249})
    pending_newer_feed = next(item for item in pending_newer_report['coverage']['externalCheckpoints']
                              if item['engine'] == 'impact-fresh')
    assert pending_newer_feed['status'] == 'incomplete', pending_newer_feed
    assert not any(item.get('instance', '').startswith('external-case-')
                   for item in pending_newer_report['cases']), pending_newer_report
    pending_replacement = engine_checkpoint('impact-fresh', 4, 270, details=external_details,
                                            omit_part=len(detail_chunks) - 1,
                                            expected_status=400)
    stale_finalize = request({'op': 'workflowEngineCheckpointFinalize', 'tenant': 'A',
                              'engine': 'impact-fresh',
                              'uploadId': detail_upload_ids[('impact-fresh', 2)],
                              'checkpointTime': 250,
                              'sourceRevision': 'impact-fresh-revision-2',
                              'completeness': 7, 'ik': 'stale-final-1'},
                             400, actor=engine_feed)
    stale_part_retry = request({'op': 'workflowEngineDetailPart', 'tenant': 'A',
                                 'engine': 'impact-fresh',
                                 'uploadId': detail_upload_ids[('impact-fresh', 2)],
                                 'partIndex': 0, 'partData': detail_chunks[0],
                                 'ik': 'stale-part-1'}, 409, actor=engine_feed)
    assert stale_part_retry['outcome'] == 'workflow-conflict', stale_part_retry
    still_pending = request({'op': 'workflowImpact', 'tenant': 'A',
                             'catalog': 'impact-procurement',
                             'node': ['property', 'v1', 'order-total'], 'at': 269})
    assert next(item for item in still_pending['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-fresh')['status'] == 'incomplete'
    replacement_checkpoint = engine_checkpoint('impact-fresh', 4, 270,
                                               details=external_details,
                                               key='fresh-04')
    assert replacement_checkpoint['outcome'] == 'applied', replacement_checkpoint
    assert engine_checkpoint('impact-fresh', 1, 200,
                             key='regress-1',
                             expected_status=409)['outcome'] == 'workflow-conflict'
    assert engine_checkpoint('impact-fresh', 6, 280, details=external_details,
                             key='gap-0001')['outcome'] == 'applied'
    gap_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                          'node': ['property', 'v1', 'order-total'], 'at': 280})
    gap_feed = next(item for item in gap_report['coverage']['externalCheckpoints']
                    if item['engine'] == 'impact-fresh')
    assert gap_feed['status'] == 'incomplete', gap_feed
    assert 'external-engine-checkpoint-incomplete' in gap_report['coverage']['issues'], gap_report
    assert not any(item.get('engine') == 'impact-fresh' for item in gap_report['paths']), gap_report
    assert not any(item.get('engine') == 'impact-fresh' for item in gap_report['cases']), gap_report

    register_engine('impact-partial')
    engine_checkpoint('impact-partial', 1, 200, cases_complete=False, source_revision='partial-rev-1')
    incomplete_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                 'node': ['property', 'v1', 'order-total'], 'at': 200})
    assert next(item for item in incomplete_report['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-partial')['status'] == 'incomplete'
    register_engine('impact-stale')
    engine_checkpoint('impact-stale', 1, 100)
    stale_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                            'node': ['property', 'v1', 'order-total'], 'at': 201})
    assert next(item for item in stale_report['coverage']['externalCheckpoints']
                if item['engine'] == 'impact-stale')['status'] == 'stale'
    empty_details = {'dependencies': [], 'definitions': [], 'cases': []}
    empty_digest = hashlib.sha256(json.dumps(empty_details, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
    scope_mismatch = {'op': 'workflowEngineDetailPart', 'tenant': 'A', 'engine': 'impact-fresh',
                      'uploadId': 'unknown-upload-1', 'partIndex': 0, 'partData': '{}',
                      'ik': 'scope-mismatch1'}
    request(scope_mismatch, 409, engine_feed)
    request({**scope_mismatch, 'uploadId': detail_upload_ids[('impact-fresh', 4)],
             'ik': 'wrong-subject-1'}, 403, actor=engine_admin)
    register_engine('impact-mask')
    engine_checkpoint('impact-mask', 1, 200, details=external_details)
    submit('secPolicy', actor='root', key='impact-mask-external-case-steps', value={
        'effect': 'deny', 'action': 'history', 'subject': 'alice',
        'table': 'WorkflowCase', 'columns': ['activeSteps']})
    masked_external = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                               'node': ['property', 'v1', 'order-total'], 'at': 300})
    masked_text = json.dumps(masked_external, sort_keys=True)
    assert 'external-case-1' not in masked_text and 'external-case-waiting' not in masked_text
    assert 'external-case-safe' not in masked_text, masked_external
    assert not any(case.get('engine') == 'impact-mask' for case in masked_external['cases']), masked_external
    assert any(path.get('engine') == 'impact-mask' for path in masked_external['paths']), masked_external
    assert 'external-details-policy-filtered' in masked_external['coverage']['issues'], masked_external
    masked_feed = next(item for item in masked_external['coverage']['externalCheckpoints']
                       if item['engine'] == 'impact-mask')
    assert masked_feed['status'] == 'incomplete', masked_external
    assert not {'dependencyCount', 'definitionCount', 'caseCount'} & set(masked_feed), masked_external
    submit('secPolicy', actor='root', key='impact-mask-external-case-steps', value=None)

    submit('secPolicy', actor='root', key='impact-hide-engine-registrations', value={
        'effect': 'deny', 'action': 'read', 'role': 'writer',
        'table': 'WorkflowEngineRegistration', 'columns': '*'})
    hidden_engine_report = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'impact-procurement',
                                    'node': ['property', 'v1', 'order-total'], 'at': 300})
    assert hidden_engine_report['coverage']['externalEngines'] == 'none-visible', hidden_engine_report
    assert hidden_engine_report['coverage']['externalCheckpoints'] == [], hidden_engine_report
    assert not any('engine-visibility' in issue for issue in hidden_engine_report['coverage']['issues']), hidden_engine_report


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

    embedded_pin, embedded_query, embedded_work = boundary_case('embedded-case', embedded_definition)
    embedded_armed = request(embedded_query)['state']
    outer, inner = embedded_armed['scopes']
    assert (outer['node'], outer['parent'], inner['node'], inner['parent']) == ('review', 0, 'supplier', outer['id'])
    assert embedded_work['human']['scope'] == outer['id'] and embedded_work['reply']['scope'] == inner['id']
    assert embedded_work['deadline']['attachedTo'] == outer['id']
    finish_human = {'op': 'workflowTokenComplete', **embedded_pin, 'at': 200, 'ik': 'embedded-human',
                    'expected': 1, 'activation': embedded_work['human']['activation'], 'values': {}}
    assert request({**finish_human, 'activation': outer['id'], 'ik': 'embedded-direct'}, 409)['outcome'] == 'workflow-invalid'

    abort_pin, abort_query, abort_work = boundary_case('embedded-abort-case', embedded_definition)
    request({**finish_human, **abort_pin, 'ik': 'embedded-abort-human',
             'activation': abort_work['human']['activation']})
    request({'op': 'workflowTokenFire', **abort_pin, 'at': 2100, 'ik': 'embedded-observe',
             'expected': 2, 'activation': abort_work['observe']['activation']})
    abort_waiting = request(abort_query)['state']
    observer, = (task for task in abort_waiting['work'] if task['element'] == 'observer')
    assert len(abort_waiting['scopes']) == 2 and 'scope' not in observer
    assert abort_waiting['scopes'][0]['tokens'] == {'humanFinished': 1}

    scoped_input = {'orderAmount': 125.5, 'decision': 'pending'}

    def scoped_data_case(instance):
        body, lookup, waiting = boundary_case(instance, scoped_data_definition, scoped_input)
        assert waiting['stage']['inputs'] == {'amountInput': 125.5}
        request({'op': 'workflowTokenComplete', **body, 'at': 200, 'ik': f'{instance}-stage',
                 'expected': 1, 'activation': waiting['stage']['activation'], 'values': {'stagedOutput': 84}})
        inspecting = request(lookup)['state']
        inspector, = (task for task in inspecting['work'] if task['element'] == 'inspect')
        outer, inner = inspecting['scopes']
        assert inspecting['data'] == scoped_input and outer['data'] == {'draftScore': 84}
        assert 'data' not in inner and inspector['inputs'] == {'candidateInput': 84}
        check_score = {'op': 'workflowTokenComplete', **body, 'at': 300, 'ik': f'{instance}-inspect',
                       'expected': 2, 'activation': inspector['activation'], 'values': {'checkedOutput': 92}}
        return body, lookup, waiting['deadline'], check_score

    data_pin, data_query, _, check_score = scoped_data_case('scoped-data-normal')
    discard_pin, discard_query, discard_deadline, check_discard = scoped_data_case('scoped-data-cancel')
    request(check_discard)
    discard_waiting = request(discard_query)['state']
    assert discard_waiting['scopes'][1]['data'] == {'checkedScore': 92}

    first, second = [task['activation'] for task in active['work']]
    finish_first = {'op': 'workflowTokenComplete', **pin, 'at': 200, 'ik': 'token-first',
                    'expected': 1, 'activation': first, 'values': {}}
    wrong = {**finish_first, 'ik': 'token-wrong', 'activation': 100}
    assert request(wrong, 409)['outcome'] == 'workflow-invalid'
    assert request(query)['state'] == active

    quote_pin = {**quote_definition, 'instance': 'quote-retry'}
    quote_query = {'op': 'workflowState', 'tenant': 'A', 'instance': quote_pin['instance']}
    request({'op': 'workflowTokenStart', **quote_pin, 'at': 100, 'ik': 'quote-start', 'values': {}})
    prepare, = request(quote_query)['state']['work']

    def quote_message(expected, work, ref, at, key):
        return {'op': 'workflowTokenTrigger', **quote_pin, 'at': at, 'ik': key, 'expected': expected,
                'activation': work['activation'], 'ref': ref}

    request(quote_message(1, prepare, 'invite', 110, 'quote-invite'))
    request(quote_message(2, prepare, 'ready', 120, 'quote-ready'))
    expired_quote, quote_timeout = request(quote_query)['state']['work']
    assert expired_quote['trigger'] == 'requestQuote' and quote_timeout['due'] == 1120
    request(quote_message(3, expired_quote, 'requestQuote', 130, 'quote-first-request'))

    terminate_definition, _ = deploy('terminate-process.bpmn', 'terminateProcess', 'terminate-package')
    terminate_pin, terminate_query, terminate_work = boundary_case('terminate-case', terminate_definition)
    stage_termination = {'op': 'workflowTokenComplete', **terminate_pin, 'at': 200, 'ik': 'terminate-stage',
                         'expected': 1, 'activation': terminate_work['stage']['activation'], 'values': {}}

    original_leader = until(leader)
    lagging = next(i for i in range(3) if i != original_leader)
    stop(lagging)
    partial_receipt = request(finish_first)
    embedded_receipt = request(finish_human)
    score_receipt = request(check_score)
    staged_termination_receipt = request(stage_termination)
    terminate_waiting = request(terminate_query)['state']
    assert terminate_waiting['tokens'] == {'staged': 1} and len(terminate_waiting['scopes']) == 1
    scoped_waiting = request(data_query)['state']
    assert scoped_waiting['data'] == scoped_input
    assert [scope['data'] for scope in scoped_waiting['scopes']] == [{'draftScore': 84}, {'checkedScore': 92}]
    publisher, = (task for task in scoped_waiting['work'] if task['element'] == 'publish')
    assert publisher['inputs'] == {'scoreInput': 92}
    assert ('flow.take', 'priorityFlow') in {(event['type'], event['element']) for event in scoped_waiting['trace']}
    embedded_marked = request(embedded_query)['state']
    assert embedded_marked['scopes'] == [{**outer, 'tokens': {'humanFinished': 1}}, inner]
    assert not embedded_marked['tokens'] and not embedded_marked['terminal']
    marked = request(query)['state']
    assert marked['state'] == 'waiting' and marked['tokens'] == {'approved': 1}
    assert marked['work'] == [active['work'][1]]
    request({'op': 'workflowTokenFire', **quote_pin, 'at': 1120, 'ik': 'quote-retry',
             'expected': 4, 'activation': quote_timeout['activation']})
    current_quote, _ = request(quote_query)['state']['work']
    assert current_quote['activation'] > expired_quote['activation']
    second_request = quote_message(5, current_quote, 'requestQuote', 1130, 'quote-second-request')
    second_request_receipt = request(second_request)
    quote_waiting = request(quote_query)['state']
    assert quote_waiting['work'][0] == {**current_quote, 'trigger': 'returnQuote'}
    snapshot = call(original_leader, 'compact')['base']
    assert snapshot >= second_request_receipt['revision'] > score_receipt['revision']
    assert score_receipt['revision'] > embedded_receipt['revision'] > partial_receipt['revision']
    start(lagging)
    recovery = {'follower': None, 'poll_error': None}

    def follower_caught_up():
        try:
            recovery['follower'] = call(lagging, 'status')
            return True if recovery['follower']['base'] >= snapshot else None
        except Exception as error:
            recovery['poll_error'] = repr(error)
            return None

    try:
        # Snapshot transfer can take longer under CI load; keep the extension local to this recovery check.
        until(follower_caught_up, seconds=60)
    except AssertionError as error:
        try:
            leader_status = call(original_leader, 'status')
        except Exception as leader_error:
            leader_status = {'error': repr(leader_error)}
        raise AssertionError(
            f"Follower {lagging} did not reach compacted base {snapshot}; "
            f"last follower status={recovery['follower']!r}; "
            f"leader {original_leader} status={leader_status!r}; "
            f"last follower poll error={recovery['poll_error']!r}"
        ) from error
    stop(original_leader)
    assert request(query)['state'] == marked
    assert request(race_query)['state'] == armed
    assert request(timer_query)['state'] == timer_armed
    assert request(correlation_query)['state'] == subscription
    assert request(kept_query)['state'] == kept and request(remind) == reminded
    assert request(cancelled_query)['state'] == cancelled_armed
    assert request(boundary_query)['state'] == correlated_armed
    assert request(receive_query)['state'] == receive_armed
    assert request(embedded_query)['state'] == embedded_marked and request(finish_human) == embedded_receipt
    assert request(abort_query)['state'] == abort_waiting
    assert request(data_query)['state'] == scoped_waiting and request(check_score) == score_receipt
    assert request(discard_query)['state'] == discard_waiting
    assert request(finish_first) == partial_receipt
    assert request(quote_query)['state'] == quote_waiting and request(second_request) == second_request_receipt
    assert request(terminate_query)['state'] == terminate_waiting
    assert request(stage_termination) == staged_termination_receipt
    abort_process = {**stage_termination, 'at': 300, 'ik': 'terminate-process', 'expected': 2,
                     'activation': terminate_work['abort']['activation']}
    terminate_receipt = request(abort_process)
    assert request(abort_process) == terminate_receipt
    terminated = request(terminate_query)['state']
    assert terminated['terminal'] and terminated['state'] == 'terminated' and terminated['instanceRevision'] == 3
    assert not terminated['tokens'] and not terminated['work'] and not terminated.get('scopes')
    termination_trace = {(event['type'], event['element']) for event in terminated['trace']}
    assert {('scope.terminate', 'abortEnd'), ('activity.discard', 'deadline'),
            ('activity.discard', 'release'), ('activity.discard', 'race')} <= termination_trace
    stale_timer = {'op': 'workflowTokenFire', **terminate_pin, 'at': 5100, 'ik': 'terminate-withdrawn-deadline',
                   'expected': 3, 'activation': terminate_work['deadline']['activation']}
    assert request(stale_timer, 409)['outcome'] == 'workflow-finished'
    assert request({**terminate_query, 'revision': staged_termination_receipt['revision']})['state'] == terminate_waiting
    late_reply = quote_message(6, expired_quote, 'returnQuote', 1140, 'quote-late-reply')
    assert request(late_reply, 409)['outcome'] == 'workflow-invalid'
    assert request(quote_query)['state'] == quote_waiting
    current_reply = quote_message(6, current_quote, 'returnQuote', 1150, 'quote-current-reply')
    quote_receipt = request(current_reply)
    assert request(current_reply) == quote_receipt
    duplicate_reply = quote_message(7, current_quote, 'returnQuote', 1160, 'quote-duplicate-reply')
    assert request(duplicate_reply, 409)['outcome'] == 'workflow-finished'
    quote_completed = request(quote_query)['state']
    assert quote_completed['terminal'] and not quote_completed['work'] and quote_completed['instanceRevision'] == 7
    assert {'type': 'choreography.reply', 'element': 'returnQuote',
            'activation': current_quote['activation']} in quote_completed['trace']
    stale = {**finish_first, 'activation': second, 'ik': 'token-stale'}
    assert request(stale, 409)['outcome'] == 'workflow-conflict'

    trigger = {'op': 'workflowTokenTrigger', **race_pin, 'at': 200, 'ik': 'event-win',
               'expected': 1, 'activation': armed['work'][1]['activation'], 'ref': 'cancelRequest'}
    # Token endpoints must keep the same tenant boundary after failover;
    # unauthorized reads or signals cannot consume another tenant's wait.
    request(race_query, 403, outside)
    request(trigger, 403, outside)
    assert request(race_query)['state'] == armed
    fired = request(trigger)
    assert request(trigger) == fired
    request({**trigger, 'ref': 'readySignal'}, 409)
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

    reply = {'op': 'workflowTokenTrigger', **embedded_pin, 'at': 300, 'ik': 'embedded-reply',
             'expected': 2, 'activation': embedded_work['reply']['activation'], 'ref': 'replySignal'}
    replied = request(reply)
    assert request(reply) == replied
    closed = request(embedded_query)['state']
    taken = [item['element'] for item in closed['trace'] if item['type'] == 'flow.take']
    assert closed['terminal'] and not closed['work'] and not closed.get('scopes')
    assert taken.count('accepted') == 1 and 'reviewFinished' in taken
    assert request({**embedded_query, 'revision': embedded_receipt['revision']})['state'] == embedded_marked
    request(embedded_query, 403, outside)

    interrupt = {'op': 'workflowTokenFire', **abort_pin, 'at': 5100, 'ik': 'embedded-interrupt',
                 'expected': 3, 'activation': abort_work['deadline']['activation']}
    interrupted = request(interrupt)
    assert request(interrupt) == interrupted
    withdrawn = request(abort_query)['state']
    discarded = {item['element'] for item in withdrawn['trace'] if item['type'] == 'activity.discard'}
    assert withdrawn['work'] == [observer] and not withdrawn.get('scopes')
    assert {'review', 'supplier', 'supplierRace', 'reply', 'late'} <= discarded
    assert not any(item['type'] in ('flow.take', 'activity.end') and
                   item['element'] in ('join', 'reviewFinished', 'accepted') for item in withdrawn['trace'])
    assert request({**reply, **abort_pin, 'at': 5200, 'ik': 'embedded-withdrawn-reply',
                    'expected': 4, 'activation': abort_work['reply']['activation']}, 409)['outcome'] == 'workflow-invalid'
    assert request({**interrupt, 'at': 20100, 'ik': 'embedded-withdrawn-timer',
                    'expected': 4, 'activation': abort_work['late']['activation']}, 409)['outcome'] == 'workflow-invalid'
    assert request(abort_query)['state'] == withdrawn
    request({**finish_human, **abort_pin, 'at': 5200, 'ik': 'embedded-observer',
             'expected': 4, 'activation': observer['activation']})
    assert request(abort_query)['state']['terminal']

    publish = {'op': 'workflowTokenComplete', **data_pin, 'at': 400, 'ik': 'scoped-data-publish',
               'expected': 3, 'activation': publisher['activation'], 'values': {'decisionOutput': 'approved'}}
    result = request(publish)
    assert request(publish) == result
    reporting = request(data_query)['state']
    assert not reporting.get('scopes') and reporting['data'] == {**scoped_input, 'decision': 'approved'}
    report, = reporting['work']
    assert report['inputs'] == {'decisionInput': 'approved'}
    request({**publish, 'at': 500, 'ik': 'scoped-data-report', 'expected': 4,
             'activation': report['activation'], 'values': {}})
    assert request(data_query)['state']['terminal']
    assert request({**data_query, 'revision': score_receipt['revision']})['state'] == scoped_waiting
    request(data_query, 403, outside)

    request({'op': 'workflowTokenFire', **discard_pin, 'at': 5100, 'ik': 'scoped-data-discard',
             'expected': 3, 'activation': discard_deadline['activation']})
    discarded = request(discard_query)['state']
    assert discarded['terminal'] and not discarded.get('scopes') and discarded['data'] == scoped_input
    assert ('activity.discard', 'publish') in {(event['type'], event['element']) for event in discarded['trace']}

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

    error_definition, _ = deploy('error-end-root.bpmn', 'errorEndRoot', 'error-end-package')
    error_pin = {**error_definition, 'instance': 'root-error-case'}
    error_query = {'op': 'workflowState', 'tenant': 'A', 'instance': error_pin['instance']}
    error_start = {'op': 'workflowTokenStart', **error_pin, 'at': 100, 'ik': 'root-error-start', 'values': {}}
    error_receipt = request(error_start)
    assert request(error_start) == error_receipt
    started_error = request(error_query)['state']
    assert started_error['state'] == 'waiting' and not started_error['terminal'], started_error
    approve, observe = started_error['work']
    assert [approve['element'], observe['element']] == ['approve', 'observe'], started_error
    fail_error = {'op': 'workflowTokenComplete', **error_pin, 'at': 200, 'ik': 'root-error-approve',
                  'expected': 1, 'activation': approve['activation'], 'values': {}}
    error_receipt = request(fail_error)
    assert request(fail_error) == error_receipt
    failed = request(error_query)['state']
    assert failed['terminal'] and failed['state'] == 'failed' and failed['errorCode'] == 'OrderRejected', failed
    assert failed['work'] == [] and not failed['tokens'], failed
    assert ('activity.throw', 'reject') in {(event['type'], event['element']) for event in failed['trace']}, failed
    assert ('process.error', 'OrderRejected') in {(event['type'], event['element']) for event in failed['trace']}, failed
    assert ('activity.discard', 'observe') in {(event['type'], event['element']) for event in failed['trace']}, failed
    stop(original_leader)
    start(original_leader)
    recovered_failure = request(error_query)['state']
    assert recovered_failure == failed

    if mcp is not None:
        # Run the MCP round-trip after the journal/failover checks so its
        # additional HTTPS requests cannot perturb their timing-sensitive path.
        operation_mcp_pin = {**operation_definition, 'instance': 'operation-impact-mcp-case'}
        operation_mcp_started = request({
            'op': 'workflowTokenStart', **operation_mcp_pin, 'at': 100,
            'ik': 'token-operation-mcp-start', 'values': original_data,
        })
        test = Path(__file__).parent.parent / 'interfaces/mcp/workflow-impact-operation-raft-test.mjs'

        def verify_operation_mcp(mode):
            leader_index = until(leader)
            env = {
                **os.environ,
                'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{mcp["gateway_port"] + leader_index}',
                'RAFTDB_HTTPS_CA': str(mcp['ca']),
                'RAFTDB_ACCESS_TOKEN': token('alice'),
                'RAFTDB_TEST_OPERATION_INSTANCE': operation_mcp_pin['instance'],
                'RAFTDB_TEST_OPERATION_REVISION': str(operation_mcp_started['revision']),
            }
            subprocess.run(['node', test, mode], env=env, check=True, timeout=30)

        verify_operation_mcp('visible')
        submit('secPolicy', actor='root', key='token-impact-hide-operation', value={
            'effect': 'deny', 'action': 'read', 'subject': 'alice',
            'table': 'WorkflowOperation', 'columns': '*'}
        )
        verify_operation_mcp('hidden')
        submit('secPolicy', actor='root', key='token-impact-hide-operation', value=None)

    print('PASS: durable BPMN scope markings, boundary and correlation waits, receipts and history across snapshot catch-up and failover')
def verify_token_binding_outputs(executor, api, submit, token, leader, until):
    """Prove token completion enforces its immutable ontology-bound output contract."""
    alice = token('alice')
    no_ontology_reader = token('token-output-no-ontology')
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

    submit('secIdentity', actor='root', subject='alice', value={
        'tenant': 'A',
        'roles': ['writer', 'ontology-author', 'ontology-reviewer', 'ontology-publisher'],
    })
    submit('secIdentity', actor='root', subject='token-output-no-ontology',
           value={'tenant': 'A', 'roles': ['writer']})
    for table in ('WorkflowDefinition', 'WorkflowCase'):
        for action in ('read', 'write'):
            submit('secPolicy', actor='root', key=f'token-output-{table}-{action}',
                   value={'effect': 'allow', 'action': action, 'role': 'writer',
                          'table': table, 'columns': '*'})

    catalog = 'token-output-contract'
    ontology_v1 = {
        'classes': [
            {'id': 'order', 'name': 'Purchase order'},
            {'id': 'organization', 'name': 'Organization'},
        ],
        'properties': [
            {'id': 'approval-status', 'name': 'Approval status', 'class': 'order', 'type': 'string'},
            {'id': 'approval-flag', 'name': 'Approved', 'class': 'order', 'type': 'boolean'},
            {'id': 'approval-score', 'name': 'Approval score', 'class': 'order', 'type': 'number'},
            {'id': 'approval-count', 'name': 'Approval count', 'class': 'order', 'type': 'integer'},
            {'id': 'order-total', 'name': 'Order total', 'class': 'order', 'type': 'number'},
            {'id': 'decimal-total', 'name': 'Decimal total', 'class': 'order', 'type': 'decimal'},
        ],
        'relationships': [],
        'rules': [
            {'id': 'supplier-rule', 'kind': 'subclass', 'child': 'order', 'parent': 'organization'},
        ],
    }

    def publish(version, document, draft):
        encoded = json.dumps(document, separators=(',', ':')).encode()
        parts = [encoded[i:i + 96].hex() for i in range(0, len(encoded), 96)]
        request({'op': 'ontologyDraft', 'tenant': 'A', 'catalog': catalog, 'version': version,
                 'draft': draft, 'parts': len(parts), 'source': f'urn:test:{draft}',
                 'ik': f'{draft}-draft'})
        for index, chunk in enumerate(parts):
            request({'op': 'ontologyPart', 'tenant': 'A', 'draft': draft, 'index': index,
                     'hex': chunk, 'ik': f'{draft}-part-{index}'})
        for operation in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
            request({'op': operation, 'tenant': 'A', 'draft': draft, 'ik': f'{draft}-{operation}'})
        return request({'op': 'ontologyGet', 'tenant': 'A', 'catalog': catalog, 'version': version})

    v1 = publish('v1', ontology_v1, 'token-output-v1')
    definition = 'token-output'
    version = 'v1'
    raw = subprocess.check_output(
        [executor, '--package', str(Path(__file__).parent / 'fixtures' / 'execution' / 'token-output.bpmn'), version]
    ).strip()
    package = json.loads(raw)
    assert package['format'] == 'raftdb-bpmn-token-bundle-v1'
    package['bindings'] = {
        'ontology': {'catalog': catalog, 'version': 'v1'},
        'tasks': [{
            'element': 'approve',
            'rule': 'supplier-rule',
            'inputs': {},
            'outputs': {
                'approvalStatus': {'property': 'approval-status', 'type': 'string'},
                'approvalFlag': {'property': 'approval-flag', 'type': 'boolean'},
                'approvalScore': {'property': 'approval-score', 'type': 'number'},
                'approvalCount': {'property': 'approval-count', 'type': 'integer'},
            },
        }],
    }
    encoded = json.dumps(package, separators=(',', ':')).encode()
    chunks = [encoded[i:i + 96].hex() for i in range(0, len(encoded), 96)]
    draft = 'token-output-package'
    scope = {'tenant': 'A', 'definition': definition, 'version': version}
    request({'op': 'workflowDraft', **scope, 'draft': draft,
             'parts': len(chunks), 'ik': f'{draft}-draft'})
    for index, chunk in enumerate(chunks):
        request({'op': 'workflowPart', 'tenant': 'A', 'draft': draft, 'index': index,
                 'hex': chunk, 'ik': f'{draft}-part-{index}'})
    deployed = request({'op': 'workflowDeploy', 'tenant': 'A', 'draft': draft,
                        'ik': f'{draft}-deploy'})
    pinned = request({'op': 'workflowDefinition', **scope})
    expected_pin = {
        'catalog': catalog,
        'version': 'v1',
        'publicationRevision': v1['publicationRevision'],
    }
    assert pinned['bindings']['ontology'] == expected_pin, pinned['bindings']

    decimal_version = 'decimal-output'
    decimal_raw = subprocess.check_output([
        executor, '--package', str(Path(__file__).parent / 'fixtures' / 'execution' / 'token-output.bpmn'),
        decimal_version,
    ]).strip()
    decimal_package = json.loads(decimal_raw)
    decimal_package['bindings'] = {
        'ontology': {'catalog': catalog, 'version': 'v1'},
        'tasks': [{
            'element': 'approve',
            'rule': 'supplier-rule',
            'inputs': {},
            'outputs': {'decimalAmount': {'property': 'decimal-total', 'type': 'decimal'}},
        }],
    }
    decimal_encoded = json.dumps(decimal_package, separators=(',', ':')).encode()
    decimal_chunks = [decimal_encoded[i:i + 96].hex() for i in range(0, len(decimal_encoded), 96)]
    decimal_draft = 'token-decimal-output-package'
    decimal_scope = {'tenant': 'A', 'definition': definition, 'version': decimal_version}
    request({'op': 'workflowDraft', **decimal_scope, 'draft': decimal_draft,
             'parts': len(decimal_chunks), 'ik': f'{decimal_draft}-draft'})
    for index, chunk in enumerate(decimal_chunks):
        request({'op': 'workflowPart', 'tenant': 'A', 'draft': decimal_draft, 'index': index,
                 'hex': chunk, 'ik': f'{decimal_draft}-part-{index}'})
    decimal_validation = request({'op': 'workflowDraftValidate', 'tenant': 'A', 'draft': decimal_draft})
    assert not decimal_validation['ready'], decimal_validation
    assert any(item['code'] == 'token-output-type-unsupported'
               for item in decimal_validation['diagnostics']), decimal_validation
    rejected_decimal = request({'op': 'workflowDeploy', 'tenant': 'A', 'draft': decimal_draft,
                                'ik': f'{decimal_draft}-deploy'}, 409)
    assert rejected_decimal['outcome'] == 'workflow-invalid', rejected_decimal
    request({'op': 'workflowDefinition', **decimal_scope}, 404)

    input_definition = 'token-input'
    input_version = 'input-v1'
    input_raw = subprocess.check_output([
        executor, '--package', str(Path(__file__).parent / 'fixtures' / 'execution' / 'token-input.bpmn'),
        input_version,
    ]).strip()
    input_package = json.loads(input_raw)
    input_package['bindings'] = {
        'ontology': {'catalog': catalog, 'version': 'v1'},
        'tasks': [{
            'element': 'approve',
            'rule': 'supplier-rule',
            'inputs': {
                'statusInput': {'property': 'approval-status', 'type': 'string'},
                'flagInput': {'property': 'approval-flag', 'type': 'boolean'},
                'scoreInput': {'property': 'approval-score', 'type': 'number'},
                'initialCountInput': {'property': 'approval-count', 'type': 'integer'},
            },
            'outputs': {'statusUpdate': {'property': 'approval-status', 'type': 'string'}},
        }, {
            'element': 'verify',
            'rule': 'supplier-rule',
            'inputs': {'countInput': {'property': 'approval-count', 'type': 'integer'}},
            'outputs': {},
        }],
    }
    input_encoded = json.dumps(input_package, separators=(',', ':')).encode()
    input_chunks = [input_encoded[i:i + 96].hex() for i in range(0, len(input_encoded), 96)]
    input_draft = 'token-input-package'
    input_scope = {'tenant': 'A', 'definition': input_definition, 'version': input_version}
    request({'op': 'workflowDraft', **input_scope, 'draft': input_draft,
             'parts': len(input_chunks), 'ik': f'{input_draft}-draft'})
    for index, chunk in enumerate(input_chunks):
        request({'op': 'workflowPart', 'tenant': 'A', 'draft': input_draft, 'index': index,
                 'hex': chunk, 'ik': f'{input_draft}-part-{index}'})
    input_deployed = request({'op': 'workflowDeploy', 'tenant': 'A', 'draft': input_draft,
                              'ik': f'{input_draft}-deploy'})
    input_pinned = request({'op': 'workflowDefinition', **input_scope})
    assert input_pinned['bindings']['ontology'] == expected_pin, input_pinned['bindings']

    decimal_input_version = 'decimal-input'
    decimal_input_raw = subprocess.check_output([
        executor, '--package', str(Path(__file__).parent / 'fixtures' / 'execution' / 'token-input.bpmn'),
        decimal_input_version,
    ]).strip()
    decimal_input_package = json.loads(decimal_input_raw)
    decimal_input_package['bindings'] = {
        'ontology': {'catalog': catalog, 'version': 'v1'},
        'tasks': [{
            'element': 'approve',
            'rule': 'supplier-rule',
            'inputs': {
                'statusInput': {'property': 'approval-status', 'type': 'string'},
                'flagInput': {'property': 'approval-flag', 'type': 'boolean'},
                'scoreInput': {'property': 'approval-score', 'type': 'number'},
                'initialCountInput': {'property': 'decimal-total', 'type': 'decimal'},
            },
            'outputs': {},
        }],
    }
    decimal_input_encoded = json.dumps(decimal_input_package, separators=(',', ':')).encode()
    decimal_input_chunks = [decimal_input_encoded[i:i + 96].hex()
                            for i in range(0, len(decimal_input_encoded), 96)]
    decimal_input_draft = 'token-decimal-input-package'
    decimal_input_scope = {'tenant': 'A', 'definition': input_definition, 'version': decimal_input_version}
    request({'op': 'workflowDraft', **decimal_input_scope, 'draft': decimal_input_draft,
             'parts': len(decimal_input_chunks), 'ik': f'{decimal_input_draft}-draft'})
    for index, chunk in enumerate(decimal_input_chunks):
        request({'op': 'workflowPart', 'tenant': 'A', 'draft': decimal_input_draft, 'index': index,
                 'hex': chunk, 'ik': f'{decimal_input_draft}-part-{index}'})
    decimal_input_validation = request({'op': 'workflowDraftValidate', 'tenant': 'A',
                                        'draft': decimal_input_draft})
    assert not decimal_input_validation['ready'], decimal_input_validation
    assert any(item['code'] == 'token-input-type-unsupported'
               for item in decimal_input_validation['diagnostics']), decimal_input_validation
    rejected_decimal_input = request({'op': 'workflowDeploy', 'tenant': 'A',
                                       'draft': decimal_input_draft,
                                       'ik': f'{decimal_input_draft}-deploy'}, 409)
    assert rejected_decimal_input['outcome'] == 'workflow-invalid', rejected_decimal_input
    request({'op': 'workflowDefinition', **decimal_input_scope}, 404)

    legacy_raw = subprocess.check_output([
        executor, '--package', str(Path(__file__).parent / 'fixtures' / 'execution' / 'parallel.bpmn'),
        'legacy-v1',
    ]).strip()
    legacy_package = json.loads(legacy_raw)
    legacy_package['bindings'] = {'ontology': {'catalog': catalog, 'version': 'v1'}, 'tasks': [
        {'element': 'approve', 'rule': 'supplier-rule',
         'inputs': {'approveTotal': {'property': 'order-total', 'type': 'number'}}, 'outputs': {}},
        {'element': 'check', 'rule': 'supplier-rule',
         'inputs': {'checkTotal': {'property': 'order-total', 'type': 'number'}}, 'outputs': {}},
    ]}
    legacy_encoded = json.dumps(legacy_package, separators=(',', ':')).encode()
    legacy_chunks = [legacy_encoded[i:i + 96].hex() for i in range(0, len(legacy_encoded), 96)]
    legacy_scope = {'tenant': 'A', 'definition': 'parallel', 'version': 'legacy-v1'}
    legacy_draft = 'legacy-token-input-package'
    request({'op': 'workflowDraft', **legacy_scope, 'draft': legacy_draft,
             'parts': len(legacy_chunks), 'ik': f'{legacy_draft}-draft'})
    for index, chunk in enumerate(legacy_chunks):
        request({'op': 'workflowPart', 'tenant': 'A', 'draft': legacy_draft, 'index': index,
                 'hex': chunk, 'ik': f'{legacy_draft}-part-{index}'})
    legacy_deployed = request({'op': 'workflowDeploy', 'tenant': 'A', 'draft': legacy_draft,
                               'ik': f'{legacy_draft}-deploy'})
    legacy_case = {**legacy_scope, 'instance': 'legacy-typed-token-input'}
    legacy_query = {'op': 'workflowState', 'tenant': 'A', 'instance': legacy_case['instance']}
    legacy_receipt = request({'op': 'workflowTokenStart', **legacy_case, 'at': 100,
                              'ik': 'legacy-token-input-start', 'values': {'orderTotal': 125.5}})
    legacy_state = request(legacy_query)['state']
    assert legacy_state['instanceRevision'] == 1
    assert legacy_state['dataRevision'] == legacy_receipt['revision']
    assert {work['element']: work['inputs'] for work in legacy_state['work']} == {
        'approve': {'approveTotal': 125.5}, 'check': {'checkTotal': 125.5}
    }, legacy_state['work']

    ontology_v2 = json.loads(json.dumps(ontology_v1))
    ontology_v2['classes'][0]['name'] = 'Purchase order, revised label'
    ontology_v2['properties'][0]['name'] = 'Review status'
    v2 = publish('v2', ontology_v2, 'token-output-v2')
    assert v2['publicationRevision'] > v1['publicationRevision']
    pinned_after_publication = request({'op': 'workflowDefinition', **scope})
    assert pinned_after_publication['bindings']['ontology'] == expected_pin
    assert pinned_after_publication['revision'] == deployed['publicationRevision']
    input_pinned_after_publication = request({'op': 'workflowDefinition', **input_scope})
    assert input_pinned_after_publication['bindings']['ontology'] == expected_pin
    assert input_pinned_after_publication['revision'] == input_deployed['publicationRevision']

    instance = 'typed-token-completion'
    case = {**scope, 'instance': instance}
    query = {'op': 'workflowState', 'tenant': 'A', 'instance': instance}
    request({'op': 'workflowTokenStart', **case, 'at': 100, 'ik': 'token-output-start',
             'values': {}})
    before = request(query)['state']
    approval, = [work for work in before['work'] if work['element'] == 'approve']

    complete = {'op': 'workflowTokenComplete', **case, 'at': 200,
                'expected': before['instanceRevision'], 'activation': approval['activation']}
    valid_values = {
        'approvalStatus': 'approved',
        'approvalFlag': True,
        # This is a binary64 number, not an exact xsd:decimal value.
        'approvalScore': 0.1,
        'approvalCount': 9007199254740991,
    }
    missing_values = {k: v for k, v in valid_values.items() if k != 'approvalFlag'}
    missing = request({**complete, 'ik': 'token-output-missing', 'values': missing_values}, 409)
    assert missing['outcome'] == 'workflow-invalid', missing
    invalid_values = [
        {'approvalStatus': 17, **{k: v for k, v in valid_values.items() if k != 'approvalStatus'}},
        {'approvalFlag': 'true', **{k: v for k, v in valid_values.items() if k != 'approvalFlag'}},
        {'approvalScore': '0.1', **{k: v for k, v in valid_values.items() if k != 'approvalScore'}},
        {'approvalCount': 2.5, **{k: v for k, v in valid_values.items() if k != 'approvalCount'}},
        {'approvalCount': 9007199254740992,
         **{k: v for k, v in valid_values.items() if k != 'approvalCount'}},
        {'approvalCount': 9007199254740993,
         **{k: v for k, v in valid_values.items() if k != 'approvalCount'}},
    ]
    for index, values in enumerate(invalid_values):
        result = request({**complete, 'ik': f'token-output-wrong-type-{index}', 'values': values}, 409)
        assert result['outcome'] == 'workflow-invalid', result
    assert request({**complete, 'ik': 'token-output-no-catalog',
                    'values': valid_values}, 403, no_ontology_reader)
    assert request(query)['state'] == before

    accepted = request({**complete, 'ik': 'token-output-valid', 'values': valid_values})
    assert request({**complete, 'ik': 'token-output-valid', 'values': valid_values}) == accepted
    current = request(query)['state']
    assert current['instanceRevision'] == before['instanceRevision'] + 1, current
    assert current['data']['approvalStatusObject'] == 'approved', current['data']
    assert current['data']['approvalFlagObject'] is True, current['data']
    assert current['data']['approvalScoreObject'] == 0.1, current['data']
    assert current['data']['approvalCountObject'] == 9007199254740991, current['data']
    assert 'approve' not in {work['element'] for work in current['work']}, current['work']

    input_instance = 'typed-token-input'
    input_case = {**input_scope, 'instance': input_instance}
    input_query = {'op': 'workflowState', 'tenant': 'A', 'instance': input_instance}
    input_start = {'op': 'workflowTokenStart', **input_case, 'at': 100, 'values': {}}
    valid_inputs = {
        'statusObject': 'approved',
        'flagObject': True,
        'scoreObject': 0.1,
        'countObject': 9007199254740991,
    }
    missing_input = request({**input_start, 'ik': 'token-input-missing', 'values': {
        key: value for key, value in valid_inputs.items() if key != 'countObject'
    }}, 409)
    assert missing_input['outcome'] == 'workflow-invalid', missing_input
    request(input_query, 404)
    invalid_inputs = [
        {'statusObject': 17, **{k: v for k, v in valid_inputs.items() if k != 'statusObject'}},
        {'flagObject': 'true', **{k: v for k, v in valid_inputs.items() if k != 'flagObject'}},
        {'scoreObject': '0.1', **{k: v for k, v in valid_inputs.items() if k != 'scoreObject'}},
        {'countObject': 2.5, **{k: v for k, v in valid_inputs.items() if k != 'countObject'}},
        {'countObject': 9007199254740992, **{k: v for k, v in valid_inputs.items() if k != 'countObject'}},
        {'countObject': 9007199254740993, **{k: v for k, v in valid_inputs.items() if k != 'countObject'}},
    ]
    for index, values in enumerate(invalid_inputs):
        rejected = request({**input_start, 'ik': f'token-input-invalid-{index}', 'values': values}, 409)
        assert rejected['outcome'] == 'workflow-invalid', rejected
        request(input_query, 404)
    accepted_input = request({**input_start, 'ik': 'token-input-valid', 'values': valid_inputs})
    assert request({**input_start, 'ik': 'token-input-valid', 'values': valid_inputs}) == accepted_input
    input_state = request(input_query)['state']
    input_work, = [work for work in input_state['work'] if work['element'] == 'approve']
    assert input_state['instanceRevision'] == 1
    assert input_state['dataRevision'] == accepted_input['revision']
    assert input_work['inputs'] == {
        'statusInput': 'approved', 'flagInput': True, 'scoreInput': 0.1,
        'initialCountInput': 9007199254740991,
    }, input_work
    assert input_state['data'] == valid_inputs, input_state['data']
    approval, = [work for work in input_state['work'] if work['element'] == 'approve']
    transition = {'op': 'workflowTokenComplete', **input_case, 'at': 200,
                  'expected': input_state['instanceRevision'], 'activation': approval['activation']}
    rejected_transition = request({**transition, 'ik': 'token-input-transition-invalid',
                                   'values': {'statusUpdate': 'approved', 'unboundUpdate': 'not-an-integer'}}, 409)
    assert rejected_transition['outcome'] == 'workflow-invalid', rejected_transition
    assert request(input_query)['state'] == input_state
    accepted_transition = request({**transition, 'ik': 'token-input-transition-valid',
                                   'values': {'statusUpdate': 'approved', 'unboundUpdate': 7}})
    assert request({**transition, 'ik': 'token-input-transition-valid',
                    'values': {'statusUpdate': 'approved', 'unboundUpdate': 7}}) == accepted_transition
    transitioned = request(input_query)['state']
    assert transitioned['instanceRevision'] == 2
    assert transitioned['dataRevision'] == accepted_transition['revision']
    assert transitioned['data']['countObject'] == 7
    verify, = [work for work in transitioned['work'] if work['element'] == 'verify']
    assert verify['inputs'] == {'countInput': 7}, verify
