"""Verify immutable, chunked BPMN publication on the real authenticated cluster."""

import base64
import json
import os
from pathlib import Path
import subprocess
import sys


def package():
    process, version = 'SupplierApproval', 'v1'
    transitions = ['advance-procurement-step-' + str(i) for i in range(7)]
    steps = ['start'] + ['procurement-review-required-phase-' + str(i) for i in range(6)] + ['approved']
    graph = {'id': process, 'version': version, 'initial': steps[0],
             'steps': {source: {event: target} for source, event, target in zip(steps, transitions, steps[1:])}}
    graph['steps'][steps[-1]] = {}
    xml = ('<?xml version="1.0" encoding="UTF-8"?>\r\n'
           '<bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL" '
           'xmlns:bpmndi="http://www.omg.org/spec/BPMN/20100524/DI" '
           'xmlns:dc="http://www.omg.org/spec/DD/20100524/DC" targetNamespace="urn:workflow:publication">\r\n'
           '<!-- Procurement review – exact source bytes -->\r\n'
           '<bpmn:process id="SupplierApproval" isExecutable="true">\r\n'
           '<bpmn:startEvent id="start"/>\r\n' +
           ''.join(f'<bpmn:userTask id="{step}"/>\r\n' for step in steps[1:-1]) +
           '<bpmn:endEvent id="approved"/>\r\n' +
           ''.join(f'<bpmn:sequenceFlow id="{event}" sourceRef="{source}" targetRef="{target}"/>\r\n'
                   for source, event, target in zip(steps, transitions, steps[1:])) +
           '</bpmn:process>\r\n<bpmndi:BPMNDiagram id="approvalDiagram">'
           '<bpmndi:BPMNPlane id="approvalPlane" bpmnElement="SupplierApproval">'
           '<bpmndi:BPMNShape id="startShape" bpmnElement="start"><dc:Bounds x="10" y="10" width="36" height="36"/>'
           '</bpmndi:BPMNShape></bpmndi:BPMNPlane></bpmndi:BPMNDiagram>\r\n</bpmn:definitions>\r\n').encode()
    payload = {'format': 'raftdb-bpmn-bundle-v1', 'graph': graph,
               'source': {'entry': 'approval.bpmn', 'files': {'approval.bpmn': base64.b64encode(xml).decode()}},
               'bindings': {'ontology': {'catalog': 'procurement', 'version': 'v1'}, 'tasks': [{
                   'element': steps[1], 'rule': 'supplier-is-organization',
                   'inputs': {'orderTotal': {'property': 'order-total', 'type': 'decimal'}},
                   'outputs': {'deliveryDate': {'property': 'delivery-date', 'type': 'date'}}}]}}
    assert len(json.dumps(graph, separators=(',', ':')).encode()) > 511
    return payload, xml, steps, transitions


def verify_publication(api, submit, token, leader, until, call, start, stop, editor_gateway=None, decision_mcp=None,
                       focus_actions=False, focus_feel_decimal=False, draft_validation_only=False,
                       focus_decision_evidence=False, focus_candidate_dmn=False):
    alice = token('alice')
    submit('secIdentity', actor='root', subject='outside', value={'tenant': 'B', 'roles': ['writer']})
    outside = token('outside')
    submit('secIdentity', actor='root', subject='colleague', value={'tenant': 'A', 'roles': ['writer']})
    colleague = token('colleague')
    for action in ('read', 'write', 'history'):
        for table in ('WorkflowDefinition', 'WorkflowCase', 'WorkflowOperation'):
            submit('secPolicy', actor='root', key=f'publication-{table}-{action}', value={
                'effect': 'allow', 'action': action, 'role': 'writer', 'table': table, 'columns': '*'})

    def request(body, actor=alice, status=200):
        def once():
            elected = leader()
            if elected is None:
                return None
            actual, result = api(elected, body, actor)
            if actual == 503 and result.get('error') in (
                'Leader/quorum unavailable', 'Quorum unavailable; retry with same idempotency key'
            ):
                return None
            assert actual == status, (body['op'], actual, status, result)
            return result
        return until(once)

    def verify_decision_mcp(mode, case_revision, recording_revision, actor=alice, rationale=None):
        if decision_mcp is None:
            return
        ca, gateway_base = decision_mcp
        node = until(leader)
        fixture = Path(__file__).parent.parent / 'interfaces/mcp/workflow-decision-explain-raft-test.mjs'
        env = {
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_base + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACCESS_TOKEN': actor,
            'RAFTDB_TEST_CASE_REVISION': str(case_revision),
            'RAFTDB_TEST_RECORDING_REVISION': str(recording_revision),
        }
        if rationale is not None:
            env['RAFTDB_TEST_RATIONALE'] = rationale
        subprocess.run(['node', fixture, mode], check=True, timeout=30, env=env)

    def verify_preview_mcp(case_revision, recording_revision, selected_revision, actor=alice, mode='full'):
        if decision_mcp is None:
            return
        ca, gateway_base = decision_mcp
        node = until(leader)
        fixture = Path(__file__).parent.parent / 'interfaces/mcp/workflow-decision-preview-raft-test.mjs'
        subprocess.run(['node', fixture, mode], check=True, timeout=30, env={
            **os.environ,
            'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{gateway_base + node}',
            'RAFTDB_HTTPS_CA': str(ca),
            'RAFTDB_ACCESS_TOKEN': actor,
            'RAFTDB_TEST_CASE_REVISION': str(case_revision),
            'RAFTDB_TEST_RECORDING_REVISION': str(recording_revision),
            'RAFTDB_TEST_SELECTED_REVISION': str(selected_revision),
        })

    catalog_sequence = 0

    def catalog_request(body, actor=alice):
        nonlocal catalog_sequence
        catalog_sequence += 1
        return request({**body, 'ik': f'workflow-binding-catalog-{catalog_sequence}'}, actor)

    def encoded(package):
        data = json.dumps(package, separators=(',', ':')).encode()
        return [data[i:i+96].hex() for i in range(0, len(data), 96)]

    def candidate(value, draft_id, actor=alice, deploy_status=409, validation_status=200):
        candidate_graph = value['graph']
        scope = {'tenant': 'A', 'definition': candidate_graph['id'], 'version': candidate_graph['version']}
        staged = {'tenant': 'A', 'draft': draft_id}
        chunks = encoded(value)
        request({'op': 'workflowDraft', **scope, **staged, 'ik': draft_id + '-draft', 'parts': len(chunks)}, actor)
        for index, chunk in enumerate(chunks):
            request({'op': 'workflowPart', **staged, 'ik': f'{draft_id}-part-{index}', 'index': index, 'hex': chunk}, actor)
        validation = request({'op': 'workflowDraftValidate', **staged}, actor, validation_status)
        if validation_status == 200:
            assert validation['revision'] == validation['checkpointRevision']
            assert validation['draftRevision'] <= validation['revision']
        if deploy_status is None:
            return validation
        deploy_body = {'op': 'workflowDeploy', **staged, 'ik': draft_id + '-deploy'}
        result = request(deploy_body, actor, deploy_status)
        if deploy_status == 409 and result.get('diagnostic'):
            assert request(deploy_body, actor, deploy_status) == result
        result['_draftValidation'] = validation
        return result

    def assert_ready_or_inspector_unavailable(report):
        codes = {item['code'] for item in report['diagnostics']}
        if 'bpmn-validation-unavailable' in codes:
            assert not report['ready'], report
        else:
            assert report['ready'] and not codes, report

    def rejected_binding(draft_id, change, diagnostic):
        invalid = json.loads(json.dumps(manifest))
        invalid['graph']['id'] = 'SupplierApproval' + draft_id
        invalid['graph']['version'] = 'v1'
        change(invalid['bindings'])
        result = candidate(invalid, draft_id)
        assert result.get('outcome') == 'workflow-invalid', (draft_id, result)
        assert result.get('diagnostic') == diagnostic, (draft_id, result)
        assert not result['_draftValidation']['ready'], result['_draftValidation']
        assert diagnostic in {item['code'] for item in result['_draftValidation']['diagnostics']}, result

    manifest, xml, steps, transitions = package()
    graph = manifest['graph']
    # Publish a small versioned catalog so the BPMN package can resolve all
    # task-level rule and typed property references before immutable deploy.
    submit('secIdentity', actor='root', subject='alice', value={
        'tenant': 'A', 'roles': ['writer', 'ontology-author', 'ontology-reviewer', 'ontology-publisher']})
    ontology = {'classes': [{'id': 'order', 'name': 'Purchase Order'}],
                'properties': [{'id': 'order-total', 'name': 'Order total', 'class': 'order', 'type': 'decimal'},
                               {'id': 'delivery-date', 'name': 'Delivery date', 'class': 'order', 'type': 'date'},
                               {'id': 'risk', 'name': 'Risk', 'class': 'order', 'type': 'string'},
                               {'id': 'review-status', 'name': 'Review status', 'class': 'order', 'type': 'string'},
                               {'id': 'decision-result', 'name': 'Decision result', 'class': 'order', 'type': 'string'},
                               {'id': 'organization-name', 'name': 'Organization name', 'class': 'organization', 'type': 'string'}],
                'relationships': [],
                'rules': [{'id': 'supplier-is-organization', 'kind': 'subclass',
                           'child': 'order', 'parent': 'order'}]}
    ontology['classes'].append({'id': 'organization', 'name': 'Organization'})
    ontology['rules'][0].update({'child': 'order', 'parent': 'organization'})
    ontology_data = json.dumps(ontology, separators=(',', ':')).encode()
    ontology_parts = [ontology_data[i:i+96].hex() for i in range(0, len(ontology_data), 96)]
    catalog_request({'op': 'ontologyDraft', 'tenant': 'A', 'catalog': 'procurement', 'version': 'v1',
                     'draft': 'procurement-v1', 'parts': len(ontology_parts), 'source': 'urn:test:procurement-v1'})
    for index, chunk in enumerate(ontology_parts):
        catalog_request({'op': 'ontologyPart', 'tenant': 'A', 'draft': 'procurement-v1', 'index': index, 'hex': chunk})
    catalog_request({'op': 'ontologyValidate', 'tenant': 'A', 'draft': 'procurement-v1'})
    catalog_request({'op': 'ontologyReview', 'tenant': 'A', 'draft': 'procurement-v1'})
    catalog_published = catalog_request({'op': 'ontologyPublish', 'tenant': 'A', 'draft': 'procurement-v1'})
    schema_draft = {'tenant': 'A', 'draft': 'procurement-schema-v1'}
    request({'op': 'ontologySchemaDraft', **schema_draft, 'catalog': 'procurement', 'version': 'v1',
             'parts': 0, 'ik': 'workflow-schema-draft-v1'})
    schema_plan = request({'op': 'ontologySchemaPreview', **schema_draft})
    schema_applied = request({'op': 'ontologySchemaApply', **schema_draft, 'base': schema_plan['base'],
                              'ik': 'workflow-schema-apply-v1'})
    order_binding = schema_plan['classes']['order']
    risk_field = next(item['field'] for item in order_binding['properties'] if item['id'] == 'risk')
    amount_field = next(item['field'] for item in order_binding['properties'] if item['id'] == 'order-total')
    review_status_field = next(item['field'] for item in order_binding['properties']
                               if item['id'] == 'review-status')
    for action in ('read', 'history', 'write'):
        submit('secPolicy', actor='root', key=f'workflow-property-{action}', value={
            'effect': 'allow', 'action': action, 'role': 'writer',
            'table': order_binding['relation'], 'columns': '*'})
    property_operation = {'op': 'workflowOperationRegister', 'tenant': 'A', 'operation': 'risk-source',
                         'version': 'v1', 'catalog': 'procurement', 'ontologyVersion': 'v1',
                         'property': 'risk', 'ik': 'risk-source-register-v1'}
    registered_operation = request(property_operation)
    assert request(property_operation) == registered_operation
    conflicting_operation = request({**property_operation, 'property': 'decision-result',
                                     'ik': 'risk-source-register-conflict'}, status=409)
    assert conflicting_operation['outcome'] == 'workflow-conflict'
    unrelated_property_operation = {'op': 'workflowOperationRegister', 'tenant': 'A',
                                   'operation': 'decision-result-source', 'version': 'v1',
                                   'catalog': 'procurement', 'ontologyVersion': 'v1',
                                   'property': 'decision-result', 'ik': 'decision-result-source-register-v1'}
    unrelated_registered_operation = request(unrelated_property_operation)
    assert request(unrelated_property_operation) == unrelated_registered_operation
    review_status_operation = {'op': 'workflowOperationRegister', 'tenant': 'A',
                              'operation': 'review-status-source', 'version': 'v1',
                              'catalog': 'procurement', 'ontologyVersion': 'v1',
                              'property': 'review-status', 'ik': 'review-status-source-register-v1'}
    registered_review_status_operation = request(review_status_operation)
    assert request(review_status_operation) == registered_review_status_operation
    amount_operation = {'op': 'workflowOperationRegister', 'tenant': 'A',
                       'operation': 'amount-source', 'version': 'v1', 'catalog': 'procurement',
                       'ontologyVersion': 'v1', 'property': 'order-total',
                       'ik': 'amount-source-register-v1'}
    registered_amount_operation = request(amount_operation)
    assert request(amount_operation) == registered_amount_operation

    operation_listing = {'op': 'workflowOperations', 'tenant': 'A', 'catalog': 'procurement',
                         'ontologyVersion': 'v1'}
    listed = request(operation_listing)
    by_name = {item['operation']: item for item in listed['operations']}
    assert set(by_name) == {'risk-source', 'decision-result-source', 'review-status-source', 'amount-source'}, by_name
    assert listed['revision'] == listed['checkpointRevision']
    assert all(item['publicationRevision'] == catalog_published['publicationRevision'] and
               item['schemaRevision'] == schema_applied['schemaRevision'] and
               'publisher' not in item for item in by_name.values())
    assert by_name['risk-source']['revision'] == registered_operation['revision']
    assert by_name['risk-source']['property'] == 'risk' and by_name['risk-source']['type'] == 'string'
    assert by_name['amount-source']['property'] == 'order-total' and by_name['amount-source']['type'] == 'decimal'
    before_registration = request({**operation_listing, 'revision': registered_operation['revision'] - 1})
    assert before_registration['operations'] == []
    request(operation_listing, outside, 403)

    # A caller allowed to read the ontology but without WorkflowOperation row
    # access gets an empty list; registration metadata is filtered by current policy.
    submit('secIdentity', actor='root', subject='catalog-only',
           value={'tenant': 'A', 'roles': ['ontology-reader']})
    catalog_only = token('catalog-only')
    assert request(operation_listing, catalog_only)['operations'] == []
    organization_name_operation = request({'op': 'workflowOperationRegister', 'tenant': 'A',
        'operation': 'organization-name-source', 'version': 'v1', 'catalog': 'procurement',
        'ontologyVersion': 'v1', 'property': 'organization-name', 'ik': 'organization-name-register'})
    assert organization_name_operation.get('outcome') == 'applied', organization_name_operation
    organization_name_row = next(item for item in request(operation_listing)['operations']
                                if item['operation'] == 'organization-name-source')
    assert organization_name_row['property'] == 'organization-name'
    assert organization_name_row['inputClass'] == 'organization'

    rejected_binding('missing-version', lambda bindings: bindings['ontology'].update(version='missing'),
                     'ontology-version-missing')
    malformed_bpmn = json.loads(json.dumps(manifest))
    malformed_bpmn['source']['files']['approval.bpmn'] = base64.b64encode(b'<bpmn:definitions').decode()
    malformed_report = candidate(malformed_bpmn, 'malformed-bpmn-draft', deploy_status=None)
    malformed_codes = {item['code'] for item in malformed_report['diagnostics']}
    if 'bpmn-validation-unavailable' in malformed_codes:
        assert not malformed_report['ready'], malformed_report
    else:
        assert not malformed_report['ready'] and 'malformed-bpmn' in malformed_codes, malformed_report
    wrong_property_type = json.loads(json.dumps(manifest))
    wrong_property_type['bindings']['tasks'][0]['inputs']['orderTotal']['type'] = 'string'
    wrong_type_report = candidate(wrong_property_type, 'property-type-mismatch-draft', deploy_status=None)
    assert not wrong_type_report['ready'] and 'property-type-mismatch' in {
        item['code'] for item in wrong_type_report['diagnostics']}, wrong_type_report
    rejected_binding('missing-task', lambda bindings: bindings['tasks'][0].update(element='unknown-task'),
                     'task-reference-unresolved')
    rejected_binding('missing-rule', lambda bindings: bindings['tasks'][0].update(rule='unknown-rule'),
                     'rule-reference-unresolved')
    rejected_binding('missing-property', lambda bindings: bindings['tasks'][0]['inputs']['orderTotal'].update(property='unknown-property'),
                     'property-reference-unresolved')
    rejected_binding('wrong-property-type', lambda bindings: bindings['tasks'][0]['inputs']['orderTotal'].update(type='string'),
                     'property-type-mismatch')

    # A same-named version published only in tenant B cannot satisfy tenant A's pin.
    submit('secIdentity', actor='root', subject='ontology-b-admin', value={
        'tenant': 'B', 'roles': ['ontology-author', 'ontology-reviewer', 'ontology-publisher']})
    tenant_b = token('ontology-b-admin')
    foreign_model = {'classes': [{'id': 'order', 'name': 'Purchase Order'}], 'properties': [],
                     'relationships': [], 'rules': []}
    foreign_data = json.dumps(foreign_model, separators=(',', ':')).encode()
    foreign_parts = [foreign_data[i:i+96].hex() for i in range(0, len(foreign_data), 96)]
    catalog_request({'op': 'ontologyDraft', 'tenant': 'B', 'catalog': 'procurement', 'version': 'v2',
                     'draft': 'foreign-v2', 'parts': len(foreign_parts), 'source': 'urn:test:foreign-v2'}, tenant_b)
    for index, chunk in enumerate(foreign_parts):
        catalog_request({'op': 'ontologyPart', 'tenant': 'B', 'draft': 'foreign-v2', 'index': index, 'hex': chunk}, tenant_b)
    for op in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
        catalog_request({'op': op, 'tenant': 'B', 'draft': 'foreign-v2'}, tenant_b)
    rejected_binding('cross-tenant-version', lambda bindings: bindings['ontology'].update(version='v2'),
                     'ontology-version-missing')
    hidden = json.loads(json.dumps(manifest))
    hidden['graph']['id'] = 'HiddenCatalogWorkflow'
    hidden['graph']['version'] = 'v1'
    hidden_status = candidate(hidden, 'hidden-catalog', colleague, 403, validation_status=403)
    assert hidden_status.get('outcome') == 'rejected: authorization denied', hidden_status
    hidden_invalid = json.loads(json.dumps(hidden))
    hidden_invalid['bindings']['ontology']['version'] = 'v2'
    hidden_status = candidate(hidden_invalid, 'hidden-invalid-catalog', colleague, 403, validation_status=403)
    assert hidden_status.get('outcome') == 'rejected: authorization denied' and 'diagnostic' not in hidden_status, hidden_status
    scope = {'tenant': 'A', 'definition': graph['id'], 'version': graph['version']}
    read = {'op': 'workflowDefinition', **scope}
    staged = {'tenant': 'A', 'draft': 'large-approval'}
    deploy = {'op': 'workflowDeploy', **staged, 'ik': 'pkg-ready-1'}
    case = {**scope, 'instance': 'purchase-42'}
    case_begin = {'op': 'workflowStart', **case, 'at': 100, 'ik': 'pkg-start-1'}
    request({'op': 'workflowPublish', 'tenant': 'A', 'ik': 'pkg-inline-oversize', 'graph': graph}, status=400)
    request(read, status=404)
    encoded_parts = encoded(manifest)
    initial = until(leader)
    # A registered deterministic DMN-style operation selects and journals a
    # transition in the same committed workflow command.
    decision_graph = {'id': 'RiskReview', 'version': 'v1', 'initial': 'Start', 'steps': {
        'Start': {'enter': 'Eligibility'},
        'Eligibility': {'approve': 'Approved', 'manual': 'ManualReview', 'review-again': 'Review'},
        'Review': {'continue': 'Eligibility'}, 'Approved': {}, 'ManualReview': {}}}
    decision_xml = ('<?xml version="1.0"?><bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL">'
                    '<bpmn:process id="RiskReview" isExecutable="true"><bpmn:startEvent id="Start"/>'
                    '<bpmn:exclusiveGateway id="Eligibility"/><bpmn:userTask id="Review"/>'
                    '<bpmn:endEvent id="Approved"/><bpmn:endEvent id="ManualReview"/><bpmn:sequenceFlow id="enter" sourceRef="Start" targetRef="Eligibility"/>'
                    '<bpmn:sequenceFlow id="approve" sourceRef="Eligibility" targetRef="Approved"/>'
                    '<bpmn:sequenceFlow id="manual" sourceRef="Eligibility" targetRef="ManualReview"/>'
                    '<bpmn:sequenceFlow id="review-again" sourceRef="Eligibility" targetRef="Review"/>'
                    '<bpmn:sequenceFlow id="continue" sourceRef="Review" targetRef="Eligibility"/>'
                    '</bpmn:process></bpmn:definitions>').encode()
    decision_package = {'format': 'raftdb-bpmn-bundle-v1', 'graph': decision_graph,
        'source': {'entry': 'risk.bpmn', 'files': {'risk.bpmn': base64.b64encode(decision_xml).decode()}},
        'bindings': {'ontology': {'catalog': 'procurement', 'version': 'v1'}, 'tasks': [{
            'element': 'Eligibility',
            'inputs': {'risk': {'property': 'risk', 'type': 'string', 'sourceOperation': {'operation': 'risk-source', 'version': 'v1'}}},
            'outputs': {'decisionResult': {'property': 'decision-result', 'type': 'string'}},
            'operation': {'id': 'decision-table-exact-match-v1', 'hitPolicy': 'unique', 'result': 'decisionResult',
                'rules': [{'when': {'risk': 'low'}, 'result': 'approve'},
                          {'when': {'risk': 'high'}, 'result': 'manual'},
                          {'when': {'risk': 'recheck'}, 'result': 'review-again'}]}}]}}
    unregistered = json.loads(json.dumps(decision_package))
    unregistered['bindings']['tasks'][0]['operation']['id'] = 'user-script-v1'
    rejected_operation = candidate(unregistered, 'unregistered-operation')
    assert rejected_operation.get('outcome') == 'workflow-invalid' and \
           rejected_operation.get('diagnostic') == 'binding-manifest-invalid', rejected_operation
    class_mismatch = json.loads(json.dumps(decision_package))
    class_mismatch['bindings']['tasks'][0]['inputs']['risk']['sourceOperation'] = {
        'operation': 'organization-name-source', 'version': 'v1'}
    class_mismatch_report = candidate(class_mismatch, 'operation-class-mismatch', deploy_status=None)
    assert not class_mismatch_report['ready'] and 'operation-binding-mismatch' in {
        item['code'] for item in class_mismatch_report['diagnostics']}, class_mismatch_report
    stale_operation = json.loads(json.dumps(decision_package))
    stale_pin = stale_operation['bindings']['tasks'][0]['inputs']['risk']['sourceOperation']
    risk_operation = by_name['risk-source']
    stale_pin.update({'registryRevision': risk_operation['revision'] + 1,
                      'evaluator': risk_operation['evaluator'],
                      'publicationRevision': risk_operation['publicationRevision'],
                      'schemaRevision': risk_operation['schemaRevision']})
    stale_report = candidate(stale_operation, 'stale-operation-pin', deploy_status=None)
    assert not stale_report['ready'] and 'operation-registry-pin-stale' in {
        item['code'] for item in stale_report['diagnostics']}, stale_report
    submit('secPolicy', actor='root', key='draft-validation-operation-hidden', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice',
        'table': 'WorkflowOperation', 'columns': '*'})
    hidden_operation = candidate(decision_package, 'hidden-operation-row', deploy_status=None)
    assert not hidden_operation['ready'] and 'operation-reference-unavailable' in {
        item['code'] for item in hidden_operation['diagnostics']}, hidden_operation
    submit('secPolicy', actor='root', key='draft-validation-operation-hidden', value=None)
    wrong_operation_type = json.loads(json.dumps(decision_package))
    wrong_operation_type['bindings']['tasks'][0]['inputs']['risk'] = {
        'property': 'order-total', 'type': 'decimal'}
    rejected_operation = candidate(wrong_operation_type, 'operation-type-mismatch')
    assert rejected_operation.get('outcome') == 'workflow-invalid' and \
           rejected_operation.get('diagnostic') == 'binding-manifest-invalid', rejected_operation
    decision_deploy = candidate(decision_package, 'risk-review-v1', deploy_status=200)
    decision_definition = request({'op': 'workflowDefinition', 'tenant': 'A', 'definition': 'RiskReview', 'version': 'v1'})
    risk_source_pin = decision_definition['bindings']['tasks'][0]['inputs']['risk']['sourceOperation']
    assert risk_source_pin['operation'] == 'risk-source' and risk_source_pin['version'] == 'v1'
    assert risk_source_pin['registryRevision'] == registered_operation['revision']
    assert risk_source_pin['publicationRevision'] == catalog_published['publicationRevision']
    assert risk_source_pin['schemaRevision'] == schema_applied['schemaRevision']
    assert risk_source_pin['evaluator'] == 'raftdb-ontology-property-v1'
    literal_decision_package = json.loads(json.dumps(decision_package))
    literal_decision_package['graph']['version'] = 'v2'
    literal_decision_package['bindings']['tasks'][0]['inputs']['risk']['allowProposedLiteral'] = True
    # This later task has a separate source property operation. It is not active
    # while the case is at Eligibility, so a literal proposal there must not
    # require the delegate to read this unrelated operation.
    literal_decision_package['bindings']['tasks'].append({
        'element': 'ManualReview', 'rule': 'supplier-is-organization',
        'inputs': {'priorResult': {'property': 'decision-result', 'type': 'string',
                                   'sourceOperation': {'operation': 'decision-result-source', 'version': 'v1'}}},
        'outputs': {},
    })
    literal_deploy = candidate(literal_decision_package, 'risk-review-literal-v2', deploy_status=200)
    assert literal_deploy['outcome'] == 'applied', literal_deploy
    literal_definition = request({'op': 'workflowDefinition', 'tenant': 'A',
                                  'definition': 'RiskReview', 'version': 'v2'})
    assert literal_definition['bindings']['tasks'][0]['inputs']['risk']['allowProposedLiteral'] is True
    assert literal_definition['bindings']['tasks'][1]['inputs']['priorResult']['sourceOperation']['operation'] == \
           'decision-result-source'
    multi_input_package = json.loads(json.dumps(decision_package))
    multi_input_package['graph']['version'] = 'v3'
    multi_input_package['bindings']['tasks'][0]['inputs'] = {
        'risk': {'property': 'risk', 'type': 'string',
                 'sourceOperation': {'operation': 'risk-source', 'version': 'v1'},
                 'allowProposedLiteral': True},
        'reviewStatus': {'property': 'review-status', 'type': 'string',
                         'sourceOperation': {'operation': 'review-status-source', 'version': 'v1'},
                         'allowProposedLiteral': True},
    }
    multi_input_package['bindings']['tasks'][0]['operation']['rules'] = [
        {'when': {'risk': 'high', 'reviewStatus': 'manual'}, 'result': 'manual'},
        {'when': {'risk': 'low', 'reviewStatus': 'approve'}, 'result': 'approve'},
    ]
    multi_input_deploy = candidate(multi_input_package, 'risk-review-multi-input-v3', deploy_status=200)
    assert multi_input_deploy['outcome'] == 'applied', multi_input_deploy
    multi_input_definition = request({'op': 'workflowDefinition', 'tenant': 'A',
                                      'definition': 'RiskReview', 'version': 'v3'})
    assert set(multi_input_definition['bindings']['tasks'][0]['inputs']) == {'risk', 'reviewStatus'}
    if focus_decision_evidence:
        from workflow.action_tests import verify_actions
        return verify_actions(request, token, leader, until, call, start, stop, None, None,
            graph['id'], graph['version'], 'RiskReview', 'v1', 'v2', 'v3', 'v4',
            order_binding['relation'], risk_field, review_status_field, decision_evidence_only=True)
    default_operation_package = json.loads(json.dumps(multi_input_package))
    default_operation_package['graph']['version'] = 'v4'
    default_operation_package['bindings']['tasks'][0]['operation']['id'] = 'decision-table-default-v1'
    default_operation_package['bindings']['tasks'][0]['operation']['default'] = 'manual'
    default_operation_deploy = candidate(default_operation_package, 'risk-review-default-v4', deploy_status=200)
    assert default_operation_deploy['outcome'] == 'applied', default_operation_deploy
    default_operation_definition = request({'op': 'workflowDefinition', 'tenant': 'A',
                                            'definition': 'RiskReview', 'version': 'v4'})
    assert default_operation_definition['bindings']['tasks'][0]['operation']['id'] == 'decision-table-default-v1'
    assert default_operation_definition['bindings']['tasks'][0]['operation']['default'] == 'manual'
    candidate_scope = {'tenant': 'A', 'definition': 'RiskReview', 'version': 'v4',
                       'instance': 'risk-candidate-dmn-preview'}
    request({'op': 'workflowStart', **candidate_scope, 'at': 210, 'ik': 'candidate-dmn-start'})
    request({'op': 'workflowSignal', **candidate_scope, 'at': 211, 'event': 'enter',
             'expected': 1, 'ik': 'candidate-dmn-enter'})
    request({'op': 'secWrite', 'ik': 'candidate-dmn-source', 'changes': [{
        'op': 'set', 'table': order_binding['relation'], 'key': 'order-candidate-dmn', 'from': 0,
        'value': {'tenant': 'A', risk_field: 'medium', review_status_field: 'not-applicable'},
    }]})
    candidate_decision = request({'op': 'workflowDecision', **candidate_scope, 'at': 212, 'expected': 2,
        'values': {'risk': {'entity': 'order-candidate-dmn'},
                   'reviewStatus': {'entity': 'order-candidate-dmn'}}, 'ik': 'candidate-dmn-decision'})
    assert candidate_decision['outcome'] == 'applied' and candidate_decision['decision']['event'] == 'manual'
    candidate_state_read_before = request({'op': 'workflowState', 'tenant': 'A',
                                           'instance': candidate_scope['instance']})
    candidate_state_before = candidate_state_read_before['state']
    candidate_preview_args = {'op': 'workflowDecisionCandidatePreview', 'tenant': 'A',
        'instance': candidate_scope['instance'], 'caseRevision': candidate_state_before['instanceRevision'],
        'revision': candidate_decision['revision'],
        'selectedRevision': candidate_decision['decision']['inputEvidence']['risk']['selectedRevision']}
    overlapping_candidates = [
        {'when': {'risk': 'medium', 'reviewStatus': 'not-applicable'}, 'result': 'approve'},
        {'when': {'risk': 'medium', 'reviewStatus': 'not-applicable'}, 'result': 'manual'},
    ]
    first_candidate = request({**candidate_preview_args, 'candidateRules': overlapping_candidates,
                               'candidateHitPolicy': 'first'})
    assert first_candidate['baseline']['event'] == 'manual'
    assert first_candidate['candidate']['event'] == 'approve'
    assert first_candidate['candidate']['outcome'] == 'matched'
    assert first_candidate['baseline']['hitPolicy'] == 'unique'
    assert first_candidate['candidate']['hitPolicy'] == 'first'
    assert first_candidate['recorded']['inputs'] == candidate_decision['decision']['inputs']
    assert first_candidate['candidate']['inputs'] == first_candidate['baseline']['inputs']
    request({**candidate_preview_args, 'candidateRules': overlapping_candidates,
             'candidateHitPolicy': 'unique'}, status=404)
    request({**candidate_preview_args, 'candidateRules': overlapping_candidates,
             'candidateHitPolicy': 'collect'}, status=400)
    fallback_candidates = [{'when': {'risk': 'high', 'reviewStatus': 'manual'}, 'result': 'manual'}]
    changed_default = request({**candidate_preview_args, 'candidateRules': fallback_candidates,
                               'candidateDefault': 'approve'})
    assert changed_default['candidate']['outcome'] == 'defaulted'
    assert changed_default['candidate']['event'] == 'approve'
    assert changed_default['candidate']['defaultTransition'] == 'approve'
    assert changed_default['candidate']['candidateDefault'] == 'approve'
    assert changed_default['baseline']['event'] == 'manual'
    assert changed_default['recorded'] == first_candidate['recorded']
    request({**candidate_preview_args, 'candidateRules': fallback_candidates,
             'candidateDefault': 'unpublished-event'}, status=404)
    candidate_state_read_after = request({'op': 'workflowState', 'tenant': 'A',
                                           'instance': candidate_scope['instance']})
    assert candidate_state_read_after['state'] == candidate_state_before
    assert candidate_state_read_after['asOfRevision'] >= candidate_state_read_before['asOfRevision']
    if focus_candidate_dmn and decision_mcp is not None:
        verify_preview_mcp(candidate_state_before['instanceRevision'], candidate_decision['revision'],
                           candidate_decision['decision']['inputEvidence']['risk']['selectedRevision'],
                           mode='candidate-dmn')
    if focus_candidate_dmn:
        return {'candidate_dmn': 'verified'}
    feel_package = json.loads(json.dumps(decision_package))
    feel_package['graph']['id'] = 'RiskReviewFeelDecimal'
    feel_package['graph']['version'] = 'v1'
    feel_xml = base64.b64decode(feel_package['source']['files']['risk.bpmn'])
    feel_xml = feel_xml.replace(b'RiskReview', b'RiskReviewFeelDecimal')
    feel_package['source']['files']['risk.bpmn'] = base64.b64encode(feel_xml).decode()
    feel_task = feel_package['bindings']['tasks'][0]
    feel_task['inputs'] = {
        'amount': {'property': 'order-total', 'type': 'decimal',
                   'sourceOperation': {'operation': 'amount-source', 'version': 'v1'}},
        'guard': {'property': 'order-total', 'type': 'decimal',
                  'sourceOperation': {'operation': 'amount-source', 'version': 'v1'}},
    }
    feel_task['operation'] = {
        'id': 'decision-table-feel-decimal-v1', 'hitPolicy': 'unique',
        'result': 'decisionResult', 'inputTypes': {'amount': 'decimal', 'guard': 'decimal'},
        'rules': [
            {'when': {'amount': '< 100.00', 'guard': '-'}, 'result': 'manual'},
            {'when': {'amount': '[100.00..250.00]', 'guard': 'not((1..2])'}, 'result': 'approve'},
            {'when': {'amount': '> 250.00', 'guard': '-'}, 'result': 'review-again'},
        ],
    }
    feel_deploy = candidate(feel_package, 'risk-review-feel-decimal-v1', deploy_status=200)
    assert feel_deploy['outcome'] == 'applied', feel_deploy
    feel_definition = request({'op': 'workflowDefinition', 'tenant': 'A',
                               'definition': 'RiskReviewFeelDecimal', 'version': 'v1'})
    assert feel_definition['bindings']['tasks'][0]['operation']['inputTypes'] == {
        'amount': 'decimal', 'guard': 'decimal'}
    invalid_feel = json.loads(json.dumps(feel_package))
    invalid_feel['graph']['version'] = 'v2'
    invalid_feel['bindings']['tasks'][0]['operation']['rules'][0]['when']['amount'] = 'not(not(> 1))'
    invalid_feel_deploy = candidate(invalid_feel, 'risk-review-feel-invalid-v2')
    assert invalid_feel_deploy.get('outcome') == 'workflow-invalid', invalid_feel_deploy

    def feel_profile_with_rule(version, unary_test):
        value = json.loads(json.dumps(feel_package))
        value['graph']['version'] = version
        value['bindings']['tasks'][0]['operation']['rules'] = [
            {'when': {'amount': unary_test, 'guard': '-'}, 'result': 'approve'}]
        return value

    max_length_unary = '>= 0' + (' ' * 252)
    assert len(max_length_unary.encode()) == 256
    max_length_deploy = candidate(feel_profile_with_rule('v2', max_length_unary),
                                  'risk-review-feel-max-length-v2', deploy_status=200)
    assert max_length_deploy['outcome'] == 'applied', max_length_deploy
    sixteen_alternatives = ','.join(['0'] * 16)
    alternatives_deploy = candidate(feel_profile_with_rule('v3', sixteen_alternatives),
                                     'risk-review-feel-max-alternatives-v3', deploy_status=200)
    assert alternatives_deploy['outcome'] == 'applied', alternatives_deploy
    too_many_alternatives = candidate(feel_profile_with_rule('v4', ','.join(['0'] * 17)),
                                      'risk-review-feel-too-many-alternatives-v4')
    assert too_many_alternatives.get('outcome') == 'workflow-invalid', too_many_alternatives
    sixteen_negated_alternatives = candidate(feel_profile_with_rule('v6', 'not(' + ','.join(['0'] * 16) + ')'),
                                              'risk-review-feel-negated-alternatives-v6', deploy_status=200)
    assert sixteen_negated_alternatives['outcome'] == 'applied', sixteen_negated_alternatives
    too_many_negated_alternatives = candidate(feel_profile_with_rule('v7', 'not(' + ','.join(['0'] * 17) + ')'),
                                                'risk-feel-too-many-negated-v7')
    assert too_many_negated_alternatives.get('outcome') == 'workflow-invalid', too_many_negated_alternatives
    too_long_unary = candidate(feel_profile_with_rule('v5', max_length_unary + ' '),
                               'risk-review-feel-too-long-v5')
    assert too_long_unary.get('outcome') == 'workflow-invalid', too_long_unary
    feel_scope = {'tenant': 'A', 'definition': 'RiskReviewFeelDecimal', 'version': 'v1',
                  'instance': 'risk-feel-decimal-boundary'}
    request({'op': 'secWrite', 'ik': 'feel-decimal-source-write', 'changes': [{
        'op': 'set', 'table': order_binding['relation'], 'key': 'order-feel-1', 'from': 0,
        'value': {'tenant': 'A', amount_field: {'$raftdb.scalar/v1': {'type': 'decimal', 'value': '100.00'}}},
    }]})
    request({'op': 'secWrite', 'ik': 'feel-decimal-guard-source-write', 'changes': [{
        'op': 'set', 'table': order_binding['relation'], 'key': 'order-feel-guard', 'from': 0,
        'value': {'tenant': 'A', amount_field: {'$raftdb.scalar/v1': {'type': 'decimal', 'value': '0'}}},
    }]})
    request({'op': 'secWrite', 'ik': 'feel-decimal-guard-two-source-write', 'changes': [{
        'op': 'set', 'table': order_binding['relation'], 'key': 'order-feel-guard-two', 'from': 0,
        'value': {'tenant': 'A', amount_field: {'$raftdb.scalar/v1': {'type': 'decimal', 'value': '2'}}},
    }]})
    request({'op': 'secWrite', 'ik': 'feel-decimal-nonrepresentable-write', 'changes': [{
        'op': 'set', 'table': order_binding['relation'], 'key': 'order-feel-nonrepresentable', 'from': 0,
        'value': {'tenant': 'A', amount_field: {'$raftdb.scalar/v1': {
            'type': 'decimal', 'value': '12345678901234567890123456789012345'}}},
    }]})
    request({'op': 'workflowStart', **feel_scope, 'at': 210, 'ik': 'feel-decimal-start'})
    request({'op': 'workflowSignal', **feel_scope, 'at': 211, 'event': 'enter',
             'expected': 1, 'ik': 'feel-decimal-enter'})
    negated_nonmatch = request({'op': 'workflowDecision', **feel_scope, 'at': 212, 'expected': 2,
                                'values': {'amount': {'entity': 'order-feel-1'},
                                           'guard': {'entity': 'order-feel-guard-two'}},
                                'ik': 'feel-decimal-negated-nonmatch'}, status=409)
    assert negated_nonmatch['outcome'] == 'workflow-invalid', negated_nonmatch
    invalid_number = request({'op': 'workflowDecision', **feel_scope, 'at': 212, 'expected': 2,
                              'values': {'amount': {'entity': 'order-feel-1'}, 'guard': {'entity': 'order-feel-nonrepresentable'}},
                              'ik': 'feel-decimal-rounding'}, status=409)
    assert invalid_number['outcome'] == 'workflow-invalid', invalid_number
    feel_command = {'op': 'workflowDecision', **feel_scope, 'at': 212, 'expected': 2,
                    'values': {'amount': {'entity': 'order-feel-1'}, 'guard': {'entity': 'order-feel-guard'}},
                    'ik': 'feel-decimal-decision'}
    feel_decided = request(feel_command)
    assert feel_decided['outcome'] == 'applied' and feel_decided['decision']['event'] == 'approve'
    assert feel_decided['decision']['inputs'] == {'amount': '100.00', 'guard': '0'}
    feel_source = feel_decided['decision']['inputEvidence']['amount']
    assert feel_source['entityKey'] == 'order-feel-1' and feel_source['field'] == amount_field
    assert feel_decided['decision']['inputEvidence']['guard']['entityKey'] == 'order-feel-guard'
    assert request(feel_command) == feel_decided
    feel_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': feel_scope['instance']})['state']
    assert feel_state['state'] == 'Approved' and feel_state['instanceRevision'] == 3
    feel_explanation = request({'op': 'workflowDecisionExplain', 'tenant': 'A', 'instance': feel_scope['instance'],
                                'caseRevision': feel_state['instanceRevision'],
                                'revision': feel_decided['revision']})
    assert feel_explanation['reproduction'] == 'matched'
    assert feel_explanation['evidence']['matchedRule']['when'] == {
        'amount': '[100.00..250.00]', 'guard': 'not((1..2])'}
    assert feel_explanation['recorded']['inputEvidence']['amount'] == feel_source
    feel_preview_args = {'op': 'workflowDecisionPreview', 'tenant': 'A', 'instance': feel_scope['instance'],
                         'caseRevision': feel_state['instanceRevision'], 'revision': feel_decided['revision'],
                         'selectedRevision': feel_source['selectedRevision']}
    feel_preview = request(feel_preview_args)
    assert feel_preview['preview']['outcome'] == 'matched'
    assert feel_preview['preview']['event'] == 'approve'
    feel_candidate_rules = [
        {'when': {'amount': '< 100.00', 'guard': '-'}, 'result': 'manual'},
        {'when': {'amount': '>= 100.00', 'guard': 'not([1..2))'}, 'result': 'approve'},
    ]
    feel_candidate = request({**feel_preview_args, 'op': 'workflowDecisionCandidatePreview',
                              'candidateRules': feel_candidate_rules})
    assert feel_candidate['candidate']['event'] == 'approve'
    assert feel_candidate['candidate']['ruleSource'] == 'candidate'
    invalid_unused_guard = request({'op': 'secWrite', 'ik': 'feel-decimal-guard-nonrepresentable-write',
        'changes': [{'op': 'set', 'table': order_binding['relation'], 'key': 'order-feel-guard', 'from': 0,
                     'value': {'tenant': 'A', amount_field: {'$raftdb.scalar/v1': {
                         'type': 'decimal', 'value': '12345678901234567890123456789012345'}}}}]})
    invalid_selected_revision = invalid_unused_guard['revision']
    invalid_preview = request({**feel_preview_args, 'selectedRevision': invalid_selected_revision}, status=404)
    assert 'preview' not in invalid_preview
    short_circuit_candidate = [{'when': {'amount': '> 100.00', 'guard': '-'}, 'result': 'approve'}]
    invalid_candidate = request({**feel_preview_args, 'op': 'workflowDecisionCandidatePreview',
                                 'selectedRevision': invalid_selected_revision,
                                 'candidateRules': short_circuit_candidate}, status=404)
    assert 'candidate' not in invalid_candidate
    if focus_feel_decimal:
        if decision_mcp is not None:
            verify_preview_mcp(feel_state['instanceRevision'], feel_decided['revision'],
                               feel_source['selectedRevision'], mode='feel-decimal-candidate')
        return {'feel_decimal': 'verified'}
    invalid_default_package = json.loads(json.dumps(default_operation_package))
    invalid_default_package['graph']['version'] = 'v5'
    invalid_default_package['bindings']['tasks'][0]['operation']['default'] = 'not-an-outgoing-event'
    invalid_default_deploy = candidate(invalid_default_package, 'risk-review-invalid-default-v5')
    assert invalid_default_deploy.get('outcome') == 'workflow-invalid', invalid_default_deploy
    malformed_literal_flag = json.loads(json.dumps(decision_package))
    malformed_literal_flag['graph']['id'] = 'RiskReviewBadLiteral'
    malformed_literal_flag['bindings']['tasks'][0]['inputs']['risk']['allowProposedLiteral'] = 'yes'
    rejected_literal_flag = candidate(malformed_literal_flag, 'risk-review-bad-literal-flag')
    assert rejected_literal_flag.get('outcome') == 'workflow-invalid', rejected_literal_flag
    assert rejected_literal_flag.get('diagnostic') == 'literal-input-option-invalid', rejected_literal_flag
    decision_scope = {'tenant': 'A', 'definition': 'RiskReview', 'version': 'v1', 'instance': 'risk-order-1'}
    request({'op': 'workflowStart', **decision_scope, 'at': 200, 'ik': 'decision-start'})
    for entity, risk, key in (('order-1', 'high', 'decision-source-high'),
                              ('order-2', 'medium', 'decision-source-medium'),
                              ('order-3', 'recheck', 'decision-source-recheck')):
        request({'op': 'secWrite', 'ik': key, 'changes': [{
            'op': 'set', 'table': order_binding['relation'], 'key': entity, 'from': 0,
            'value': {'tenant': 'A', risk_field: risk},
        }]})
    request({'op': 'workflowSignal', **decision_scope, 'at': 201, 'event': 'enter',
             'expected': 1, 'ik': 'decision-enter'})
    rationale = 'Reviewed supplier evidence – invoice accepted.'
    decision_command = {'op': 'workflowDecision', **decision_scope, 'at': 202, 'expected': 2,
                        'values': {'risk': {'entity': 'order-1'}}, 'ik': 'decision-high',
                        'rationale': rationale}
    for label, invalid in [('empty', ''), ('blank', ' \t'), ('unicode-blank', '\u00a0'),
                           ('control', 'line\nbreak'), ('c1-control', 'before\u0085after'),
                           ('bytes', 'é' * 65), ('null', None), ('object', {'actor': 'root'})]:
        malformed_rationale = request({**decision_command, 'ik': f'decision-rationale-{label}',
                                       'rationale': invalid}, status=400)
        assert 'outcome' not in malformed_rationale
    before_invalid_decisions = request({'op': 'workflowState', 'tenant': 'A',
                                        'instance': decision_scope['instance']})['state']
    assert before_invalid_decisions['state'] == 'Eligibility' and before_invalid_decisions['instanceRevision'] == 2
    denied = request(decision_command, colleague, 403)
    assert denied.get('outcome') == 'rejected: authorization denied' and 'decision' not in denied
    no_match = request({**decision_command, 'values': {'risk': {'entity': 'order-2'}}, 'ik': 'decision-no-match'}, status=409)
    assert no_match['outcome'] == 'workflow-invalid'
    missing_value = request({**decision_command, 'values': {'risk': {'entity': 'order-missing'}},
                             'ik': 'decision-source-missing'}, status=409)
    assert missing_value['outcome'] == 'workflow-invalid'
    malformed_multi = request({**decision_command, 'values': {'risk': {'entity': ['order-1', 'order-2']}},
                               'ik': 'decision-source-multiple'}, status=400)
    assert 'outcome' not in malformed_multi
    for action in ('read', 'history'):
        submit('secPolicy', actor='root', key=f'workflow-property-mask-{action}', value={
            'effect': 'deny', 'action': action, 'subject': 'alice',
            'table': order_binding['relation'], 'columns': [risk_field]})
    masked_value = request({**decision_command, 'ik': 'decision-source-masked'}, status=409)
    assert masked_value['outcome'] == 'workflow-invalid'
    for action in ('read', 'history'):
        submit('secPolicy', actor='root', key=f'workflow-property-mask-{action}', value=None)
    unchanged = request({'op': 'workflowState', 'tenant': 'A', 'instance': decision_scope['instance']})['state']
    assert unchanged['state'] == 'Eligibility' and unchanged['instanceRevision'] == 2, unchanged
    decided = request(decision_command)
    assert decided['outcome'] == 'applied' and decided['decision']['event'] == 'manual'
    assert decided['decision']['outputs'] == {'decisionResult': 'manual'}
    assert decided['decision']['activityId'] == 'Eligibility'
    assert decided['decision']['tableSource'] == 'workflow-definition'
    assert decided['decision']['inputSource'] == 'ontology-property'
    assert decided['decision']['rationale'] == rationale
    assert decided['decision']['inputs'] == {'risk': 'high'}
    assert decided['decision']['evaluator'] == 'raftdb-ontology-property-v1'
    source_evidence = decided['decision']['inputEvidence']['risk']
    assert source_evidence['entityKey'] == 'order-1' and source_evidence['field'] == risk_field
    assert source_evidence['recordingRevision'] < decided['revision']
    assert source_evidence['operationRevision'] == registered_operation['revision']
    assert source_evidence['evaluator'] == decided['decision']['evaluator'] == 'raftdb-ontology-property-v1'
    assert source_evidence['selectedRevision'] < decided['revision']
    assert source_evidence['validFrom'] <= decided['decision']['validTime']
    assert source_evidence['validTo'] is None or decided['decision']['validTime'] < source_evidence['validTo']
    assert source_evidence['ontology']['publicationRevision'] == catalog_published['publicationRevision']
    assert source_evidence['ontology']['schemaRevision'] == schema_applied['schemaRevision']
    assert decided['decision']['definition']['publicationRevision'] == decision_deploy['publicationRevision']
    assert request(decision_command) == decided
    changed_rationale = request({**decision_command, 'rationale': 'Changed after commit'}, status=409)
    assert changed_rationale['outcome'] == 'rejected: idempotency key conflict'
    decision_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': decision_scope['instance']})['state']
    assert decision_state['state'] == 'ManualReview' and decision_state['decision'] == decided['decision']
    explain_args = {'op': 'workflowDecisionExplain', 'tenant': 'A', 'instance': decision_scope['instance'],
                    'caseRevision': decision_state['instanceRevision'], 'revision': decided['revision']}
    explanation = request(explain_args)
    assert explanation['recorded']['recordingRevision'] == decided['revision']
    assert explanation['recorded']['caseRevision'] == decision_state['instanceRevision']
    assert explanation['recorded']['activityId'] == 'Eligibility'
    assert explanation['recorded']['activityOccurrenceId'] == f"A/{decision_scope['instance']}:{decision_state['instanceRevision']}"
    assert explanation['recorded']['inputSource'] == 'ontology-property'
    assert explanation['recorded']['inputs'] == {'risk': 'high'}
    assert explanation['recorded']['inputEvidence']['risk'] == source_evidence
    assert explanation['recorded']['outputs'] == {'decisionResult': 'manual'}
    assert explanation['recorded']['event'] == 'manual'
    assert explanation['recorded']['actor'] == 'alice'
    assert explanation['recorded']['rationale'] == rationale
    assert explanation['evidence']['matchedRule']['result'] == 'manual'
    assert explanation['reproduction'] == 'matched'

    # A visit to the same decision task receives a distinct durable occurrence ID.
    loop_scope = {**decision_scope, 'instance': 'risk-order-loop'}
    request({'op': 'workflowStart', **loop_scope, 'at': 203, 'ik': 'decision-loop-start'})
    request({'op': 'workflowSignal', **loop_scope, 'at': 204, 'event': 'enter',
             'expected': 1, 'ik': 'decision-loop-enter-1'})
    loop_first_command = {'op': 'workflowDecision', **loop_scope, 'at': 205, 'expected': 2,
                          'values': {'risk': {'entity': 'order-3'}}, 'ik': 'decision-loop-first'}
    loop_first = request(loop_first_command)
    assert loop_first['outcome'] == 'applied' and loop_first['decision']['activityId'] == 'Eligibility'
    assert loop_first['decision']['activityOccurrenceId'] == 'A/risk-order-loop:3', loop_first
    assert request(loop_first_command) == loop_first
    assert request({'op': 'workflowState', 'tenant': 'A', 'instance': loop_scope['instance']})['state']['state'] == 'Review'
    request({'op': 'workflowSignal', **loop_scope, 'at': 206, 'event': 'continue',
             'expected': 3, 'ik': 'decision-loop-continue'})
    loop_rationale = 'Second review confirmed the same source revision.'
    loop_second_command = {'op': 'workflowDecision', **loop_scope, 'at': 207, 'expected': 4,
                           'values': {'risk': {'entity': 'order-3'}}, 'ik': 'decision-loop-second',
                           'rationale': loop_rationale}
    loop_second = request(loop_second_command)
    assert loop_second['outcome'] == 'applied' and loop_second['decision']['activityId'] == 'Eligibility'
    assert loop_second['decision']['activityOccurrenceId'] == 'A/risk-order-loop:5', loop_second
    assert loop_second['decision']['activityOccurrenceId'] != loop_first['decision']['activityOccurrenceId']
    assert request(loop_second_command) == loop_second
    loop_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': loop_scope['instance']})['state']
    assert loop_state['state'] == 'Review' and loop_state['instanceRevision'] == 5
    loop_explanation = request({'op': 'workflowDecisionExplain', 'tenant': 'A',
        'instance': loop_scope['instance'], 'caseRevision': loop_state['instanceRevision'],
        'revision': loop_second['revision']})
    assert loop_explanation['recorded']['activityId'] == 'Eligibility'
    assert loop_explanation['recorded']['activityOccurrenceId'] == 'A/risk-order-loop:5'

    # Inject a leader crash while this fixture is still small. Require the
    # surviving voters to be current already, so this test isolates decision
    # receipt replay and does not enter the large-history snapshot catch-up path.
    def current_small_cluster():
        elected = leader()
        if elected is None:
            return None
        states = {index: call(index, 'status') for index in range(3)}
        leader_state = states[elected]
        target = leader_state['commit']
        if leader_state['role'] != 2 or any(state['term'] != leader_state['term'] for state in states.values()):
            return None
        if any(state['snapshotReceive']['total'] != 0 for state in states.values()):
            return None
        if any(state['base'] != leader_state['base'] or state['last'] < target for state in states.values()):
            return None
        if target - min(state['commit'] for state in states.values()) > 1:
            return None
        if all(state['commit'] == target and state['applied'] == target for state in states.values()):
            return elected, states
        return None

    try:
        decision_leader, before_failover = until(current_small_cluster, 5)
    except AssertionError as error:
        statuses = {index: call(index, 'status') for index in range(3)}
        raise AssertionError(f'pre-failover voters did not apply the same small-log commit; statuses={statuses}') from error
    stop(decision_leader)

    observed_leader = None
    observed_term = None
    stable_observations = 0

    def synchronized_replacement():
        nonlocal observed_leader, observed_term, stable_observations
        elected = leader()
        if elected is None:
            observed_leader = observed_term = None
            stable_observations = 0
            return None
        status = call(elected, 'status')
        if status['role'] != 2 or status['applied'] != status['commit']:
            observed_leader = observed_term = None
            stable_observations = 0
            return None
        if elected == observed_leader and status['term'] == observed_term:
            stable_observations += 1
        else:
            observed_leader, observed_term = elected, status['term']
            stable_observations = 1
        return elected if stable_observations >= 3 else None

    replacement = until(synchronized_replacement, 30)
    assert replacement != decision_leader
    try:
        recovered_receipt = request(loop_second_command)
    except AssertionError as error:
        survivors = {index: call(index, 'status') for index in range(3) if index != decision_leader}
        raise AssertionError(f'bound decision retry after leader loss timed out; statuses={survivors}') from error
    assert recovered_receipt == loop_second
    recovered_state = request({'op': 'workflowState', 'tenant': 'A',
                               'instance': loop_scope['instance']})['state']
    assert recovered_state['state'] == 'Review' and recovered_state['instanceRevision'] == 5
    recovered_explanation = request({'op': 'workflowDecisionExplain', 'tenant': 'A',
        'instance': loop_scope['instance'], 'caseRevision': recovered_state['instanceRevision'],
        'revision': loop_second['revision']})
    assert recovered_explanation['recorded']['activityOccurrenceId'] == 'A/risk-order-loop:5'
    assert recovered_explanation['recorded']['rationale'] == loop_rationale

    start(decision_leader)

    def synchronized_restored_cluster():
        elected = leader()
        if elected is None:
            return None
        states = {index: call(index, 'status') for index in range(3)}
        committed = states[elected]['commit']
        if states[elected]['role'] != 2:
            return None
        if all(state['commit'] == committed and state['applied'] == committed
               for state in states.values()):
            return elected
        return None

    assert until(synchronized_restored_cluster, 30) is not None

    lagging = next(i for i in range(3) if i != decision_leader)
    if not (focus_actions or focus_feel_decimal or draft_validation_only):
        stop(lagging)
    draft = {'op': 'workflowDraft', **scope, **staged, 'ik': 'pkg-draft-1', 'parts': len(encoded_parts)}
    request(draft)
    first = {'op': 'workflowPart', **staged, 'ik': 'pkg-part-0', 'index': 0, 'hex': encoded_parts[0]}
    request(first, colleague, 403)
    saved_part = request(first)
    assert request(first) == saved_part
    assert request({**first, 'ik': 'pkg-part-overwrite', 'hex': '00'}, status=409)['outcome'] == 'workflow-conflict'
    assert request({**deploy, 'ik': 'pkg-incomplete'}, status=409)['outcome'] == 'workflow-invalid'
    request(case_begin, status=409)
    for index in reversed(range(1, len(encoded_parts))):
        request({'op': 'workflowPart', **staged, 'ik': f'pkg-part-{index}', 'index': index, 'hex': encoded_parts[index]})
    request(read, status=404)
    validation = request({'op': 'workflowDraftValidate', **staged})
    assert_ready_or_inspector_unavailable(validation)
    assert validation['draftRevision'] > 0 and validation['revision'] == validation['checkpointRevision']
    repeated_validation = request({'op': 'workflowDraftValidate', **staged})
    assert repeated_validation['draftRevision'] == validation['draftRevision']
    fenced_validation = request({'op': 'workflowDraftValidate', **staged, 'revision': validation['revision']})
    assert fenced_validation['revision'] == validation['revision'], fenced_validation
    request({'op': 'workflowDraftValidate', **staged, 'revison': validation['revision']}, status=400)
    request(read, status=404)
    # Authorization follows the current caller, not draft authorship.
    submit('secIdentity', actor='root', subject='draft-reader',
           value={'tenant': 'A', 'roles': ['writer', 'ontology-reader']})
    draft_reader = token('draft-reader')
    reader_validation = request({'op': 'workflowDraftValidate', **staged}, draft_reader)
    assert_ready_or_inspector_unavailable(reader_validation)
    request({'op': 'workflowDraftValidate', **staged}, colleague, 403)
    # A caller with permission can validate both the current package and a pinned
    # historical package revision. Column filtering must fail closed for every
    # definition field disclosed or inspected by draft validation.
    historical_revision = validation['revision']
    historical_validation = request({'op': 'workflowDraftValidate', **staged,
                                      'revision': historical_revision}, draft_reader)
    assert_ready_or_inspector_unavailable(historical_validation)
    assert historical_validation['freshness'] == 'historical', historical_validation
    for field in ('definition', 'graph', 'bundle', 'bindings'):
        policy_key = f'draft-validation-mask-{field}'
        submit('secPolicy', actor='root', key=policy_key, value={
            'effect': 'deny', 'action': 'read', 'subject': 'draft-reader',
            'table': 'WorkflowDefinition', 'columns': [field]})
        request({'op': 'workflowDraftValidate', **staged}, draft_reader, 404)
        request({'op': 'workflowDraftValidate', **staged,
                 'revision': historical_revision}, draft_reader, 404)
        submit('secPolicy', actor='root', key=policy_key, value=None)
    request({'op': 'workflowDraftValidate', **staged}, outside, 403)
    submit('secPolicy', actor='root', key='draft-validation-hidden', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice',
        'table': 'WorkflowDefinition', 'columns': '*'})
    request({'op': 'workflowDraftValidate', **staged}, status=404)
    submit('secPolicy', actor='root', key='draft-validation-hidden', value=None)
    if draft_validation_only:
        deployed = request(deploy)
        definition = request(read)

        # A definition-level condition must apply to draft validation exactly as
        # it does to workflowDefinition, including when assembly fails.
        invalid_source = json.loads(json.dumps(manifest))
        invalid_source['graph']['id'] = 'HiddenDraft'
        invalid_source['graph']['version'] = 'v1'
        invalid_source.pop('bindings', None)
        invalid_source['source']['files'] = {}
        assembly_failure = candidate(invalid_source, 'format-filter-assembly-failure',
                                     deploy_status=None)
        assert not assembly_failure['ready'] and 'draft-package-invalid' in {
            item['code'] for item in assembly_failure['diagnostics']}, assembly_failure
        submit('secPolicy', actor='root', key='draft-validation-format-hidden', value={
            'effect': 'deny', 'action': 'read', 'subject': 'alice',
            'table': 'WorkflowDefinition', 'columns': '*',
            'where': {'field': 'format', 'equals': 'raftdb-bpmn-bundle-v1'}})
        request(read, status=404)
        request({'op': 'workflowDraftValidate', **staged}, status=404)
        hidden_assembly_failure = candidate(invalid_source, 'format-filter-assembly-hidden',
                                            deploy_status=None, validation_status=404)
        assert 'diagnostics' not in hidden_assembly_failure, hidden_assembly_failure
        submit('secPolicy', actor='root', key='draft-validation-format-hidden', value=None)

        if editor_gateway:
            editor_gateway(alice, {'tenant': 'A', 'catalog': 'procurement', 'version': 'v1'},
                           {'tenant': 'A', 'definition': graph['id'], 'version': graph['version']},
                           definition, outside, staged['draft'])
        return
    request(deploy, outside, 403)
    elected = until(leader)
    if not (focus_actions or focus_feel_decimal or draft_validation_only):
        remaining = next(i for i in range(3) if i not in (elected, lagging))
        commit = call(elected, 'status')['commit']
        stop(remaining)
        status, result = api(elected, deploy, alice)
        assert status == 503 and call(elected, 'status')['commit'] == commit, (status, result)
        start(remaining)
    deployed = request(deploy)
    assert request(deploy) == deployed
    if not (focus_actions or focus_feel_decimal):
        assert deployed['publicationRevision'] > commit
    assert request({**deploy, 'ik': 'pkg-repeat-ready'})['publicationRevision'] == deployed['publicationRevision']
    definition = request(read)
    assert definition['graph'] == graph and definition['publisher'] == 'alice'
    assert definition['bundle'] == manifest['source']
    assert definition['bindings']['ontology'] == {'catalog': 'procurement', 'version': 'v1',
                                                   'publicationRevision': catalog_published['publicationRevision']}
    assert definition['bindings']['tasks'] == [{
        'element': steps[1], 'rule': 'supplier-is-organization',
        'inputs': {'orderTotal': {'property': 'order-total', 'class': 'order', 'type': 'decimal'}},
        'outputs': {'deliveryDate': {'property': 'delivery-date', 'class': 'order', 'type': 'date'}}}]
    changed_bindings = json.loads(json.dumps(manifest))
    changed_bindings['bindings']['tasks'][0]['inputs'] = {}
    assert candidate(changed_bindings, 'binding-immutable', deploy_status=409).get('outcome') == 'workflow-conflict'
    assert base64.b64decode(definition['bundle']['files']['approval.bpmn'], validate=True) == xml
    request({**read, 'revision': deployed['publicationRevision'] - 1}, status=404)
    assert request({**read, 'revision': deployed['publicationRevision']}) == definition
    request(read, outside, 403)

    started = request({**case_begin, 'ik': 'pkg-start-under-definition'})
    signal = {'op': 'workflowSignal', **case, 'ik': 'pkg-first-step', 'at': 101, 'event': transitions[0], 'expected': 1}
    advanced = request(signal)
    state = {'op': 'workflowState', 'tenant': 'A', 'instance': case['instance']}
    current_state = request(state)
    assert current_state['state']['state'] == steps[1]
    assert current_state['checkpoint']['kind'] == 'raft-journal'
    assert current_state['checkpoint']['revision'] == current_state['freshness']['checkpointRevision']
    assert current_state['freshness'] == {'status': 'current',
                                          'checkpointRevision': current_state['asOfRevision'],
                                          'dataRevision': current_state['asOfRevision']}
    assert current_state['coverage'] == {'complete': True, 'scope': 'authorized-single-instance', 'issues': []}
    historical_state = request({**state, 'revision': started['revision']})
    assert historical_state['state']['state'] == steps[0]
    assert historical_state['freshness']['status'] == 'historical'
    assert historical_state['freshness']['dataRevision'] == started['revision']
    assert historical_state['checkpoint']['revision'] >= historical_state['freshness']['dataRevision']

    # Reverse ontology impact reaches the exact immutable task binding and the
    # active case that is waiting at that step, under one committed read fence.
    property_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'procurement',
                               'node': ['property', 'v1', 'order-total']})
    assert property_impact['freshness']['status'] == 'current', property_impact
    assert property_impact['checkpoint']['revision'] == property_impact['freshness']['checkpointRevision']
    assert property_impact['coverage']['complete'], property_impact
    assert any(path.get('step') == steps[1] and path['nodes'][-1] ==
               ['definition', 'v1', 'SupplierApproval'] for path in property_impact['paths']), property_impact
    affected_case = next(item for item in property_impact['cases'] if item['instance'] == case['instance'])
    assert affected_case['step'] == steps[1] and affected_case['position'] == 'at-affected-step', affected_case
    assert affected_case['eventRevision'] == advanced['revision'], (affected_case, advanced)
    rule_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'procurement',
                           'node': ['rule', 'v1', 'supplier-is-organization']})
    assert any(path.get('step') == steps[1] for path in rule_impact['paths']), rule_impact
    assert any(item['instance'] == case['instance'] for item in rule_impact['cases']), rule_impact
    submit('secPolicy', actor='root', key='impact-hide-case-state', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase', 'columns': ['state']})
    masked_impact = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'procurement',
                             'node': ['property', 'v1', 'order-total']})
    assert not any(item['instance'] == case['instance'] for item in masked_impact['cases']), masked_impact
    submit('secPolicy', actor='root', key='impact-hide-case-state', value=None)
    before_start = request({'op': 'workflowImpact', 'tenant': 'A', 'catalog': 'procurement',
                            'node': ['property', 'v1', 'order-total'], 'revision': started['revision'],
                            'at': 101})
    assert before_start['freshness']['status'] == 'historical', before_start
    prior_case = next(item for item in before_start['cases'] if item['instance'] == case['instance'])
    assert prior_case['step'] == 'start' and prior_case['position'] == 'can-reach-affected-step', prior_case
    request({'op': 'workflowImpact', 'tenant': 'B', 'catalog': 'procurement',
             'node': ['property', 'v1', 'order-total']}, outside, 403)


    after_explanation = request({'op': 'workflowState', 'tenant': 'A',
                                 'instance': decision_scope['instance']})['state']
    assert after_explanation['instanceRevision'] == decision_state['instanceRevision']
    assert after_explanation['decision'] == decided['decision']
    for action in ('read', 'history'):
        submit('secPolicy', actor='root', key=f'workflow-property-explain-mask-{action}', value={
            'effect': 'deny', 'action': action, 'subject': 'alice',
            'table': order_binding['relation'], 'columns': [risk_field]})
    request(explain_args, status=404)
    for action in ('read', 'history'):
        submit('secPolicy', actor='root', key=f'workflow-property-explain-mask-{action}', value=None)
    request({**explain_args, 'caseRevision': decision_state['instanceRevision'] + 500}, status=404)
    request({**explain_args, 'revision': decided['revision'] - 1}, status=404)
    request(explain_args, outside, 403)
    preview_args = {'op': 'workflowDecisionPreview', 'tenant': 'A', 'instance': decision_scope['instance'],
                    'caseRevision': decision_state['instanceRevision'], 'revision': decided['revision'],
                    'selectedRevision': source_evidence['selectedRevision']}
    preview = request(preview_args)
    assert preview['kind'] == 'counterfactual-preview'
    assert preview['recorded']['recordingRevision'] == decided['revision']
    assert preview['preview']['outcome'] == 'matched'
    assert preview['preview']['event'] == 'manual' and preview['preview']['nextStep'] == 'ManualReview'
    assert preview['preview']['inputs'] == {'risk': 'high'}
    assert preview['preview']['selectedRevision'] == source_evidence['selectedRevision']
    assert preview['preview']['inputEvidence']['risk']['entityKey'] == 'order-1'
    assert request(preview_args) == preview

    request(preview_args, outside, 403)
    if decision_mcp is not None:
        case_revision = decision_state['instanceRevision']
        recording_revision = decided['revision']
        verify_decision_mcp('visible', case_revision, recording_revision, rationale=rationale)
        verify_decision_mcp('missing', case_revision, recording_revision)
        verify_decision_mcp('tenant-denied', case_revision, recording_revision, outside)
        submit('secIdentity', actor='root', subject='alice', value={'tenant': 'A', 'roles': ['writer']})
        verify_decision_mcp('ontology-denied', case_revision, recording_revision)
        request(preview_args, status=404)

        submit('secIdentity', actor='root', subject='alice', value={
            'tenant': 'A', 'roles': ['writer', 'ontology-author', 'ontology-reviewer', 'ontology-publisher']})
        submit('secPolicy', actor='root', key='decision-hide-recorded-evidence', value={
            'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'WorkflowCase', 'columns': ['decision']})
        verify_decision_mcp('evidence-hidden', case_revision, recording_revision)
        submit('secPolicy', actor='root', key='decision-hide-recorded-evidence', value=None)
        submit('secPolicy', actor='root', key='publication-WorkflowCase-history', value=None)
        verify_decision_mcp('history-denied', case_revision, recording_revision)
        request(preview_args, status=404)
        submit('secPolicy', actor='root', key='publication-WorkflowCase-history', value={
            'effect': 'allow', 'action': 'history', 'role': 'writer', 'table': 'WorkflowCase', 'columns': '*'})
        submit('secPolicy', actor='root', key='publication-WorkflowDefinition-read', value=None)
        verify_decision_mcp('definition-hidden', case_revision, recording_revision)
        request(preview_args, status=404)
        submit('secPolicy', actor='root', key='publication-WorkflowDefinition-read', value={
            'effect': 'allow', 'action': 'read', 'role': 'writer', 'table': 'WorkflowDefinition', 'columns': '*'})
    correction = request({'op': 'secWrite', 'ik': 'decision-source-correction',
        'changes': [{'op': 'set', 'table': order_binding['relation'], 'key': 'order-1', 'from': 202,
                     'value': {'tenant': 'A', risk_field: 'low'}}]})
    corrected_preview = request({**preview_args, 'selectedRevision': correction['revision']})
    assert corrected_preview['preview']['outcome'] == 'matched'
    assert corrected_preview['preview']['inputs'] == {'risk': 'low'}
    assert corrected_preview['preview']['event'] == 'approve'
    assert corrected_preview['preview']['nextStep'] == 'Approved'
    assert corrected_preview['preview']['inputEvidence']['risk']['selectedRevision'] == correction['revision']
    assert request({'op': 'workflowState', 'tenant': 'A', 'instance': decision_scope['instance']})['state'] == decision_state
    no_match_correction = request({'op': 'secWrite', 'ik': 'decision-source-no-match',
        'changes': [{'op': 'set', 'table': order_binding['relation'], 'key': 'order-1', 'from': 202,
                     'value': {'tenant': 'A', risk_field: 'medium'}}]})
    no_match_preview = request({**preview_args, 'selectedRevision': no_match_correction['revision']})
    assert no_match_preview['preview']['outcome'] == 'no-match'
    assert no_match_preview['preview']['event'] is None
    assert no_match_preview['preview']['nextStep'] is None
    submit('secPolicy', actor='root', key='preview-hide-property-history', value={
        'effect': 'deny', 'action': 'history', 'subject': 'alice',
        'table': order_binding['relation'], 'columns': [risk_field]})
    hidden_preview = request({**preview_args, 'selectedRevision': no_match_correction['revision']}, status=404)
    assert 'preview' not in hidden_preview
    submit('secPolicy', actor='root', key='preview-hide-property-history', value=None)
    assert decision_deploy['publicationRevision'] > catalog_published['publicationRevision']


    if editor_gateway:
        editor_gateway(alice, {'tenant': 'A', 'catalog': 'procurement', 'version': 'v1'},
                       {'tenant': 'A', 'definition': graph['id'], 'version': graph['version']}, definition, outside, 'large-approval')
    if decision_mcp is not None:
        # Exercise the MCP adapter before the later parked lagging-follower
        # snapshot wait. The candidate preview is read-only and needs only the
        # current leader; the wait itself remains unchanged below.
        verify_preview_mcp(case_revision, recording_revision, source_evidence['selectedRevision'])
        verify_preview_mcp(case_revision, recording_revision, source_evidence['selectedRevision'],
                           actor=outside, mode='tenant-denied')
        submit('secPolicy', actor='root', key='candidate-mcp-hide-source', value={
            'effect': 'deny', 'action': 'history', 'subject': 'alice',
            'table': order_binding['relation'], 'columns': [risk_field]})
        verify_preview_mcp(case_revision, recording_revision, source_evidence['selectedRevision'],
                           mode='masked')
        submit('secPolicy', actor='root', key='candidate-mcp-hide-source', value=None)
    if not (focus_actions or focus_feel_decimal):
        snapshot = call(elected, 'compact')['base']
        assert snapshot >= advanced['revision']
        start(lagging)
        try:
            # Snapshot transfer can take longer than the generic 12-second
            # condition wait on hosted runners. Keep the wait bounded while
            # allowing the receiver to finish and report both peers on failure.
            until(lambda: True if call(lagging, 'status')['base'] >= snapshot else None,
                  seconds=60)
        except AssertionError as error:
            try:
                leader_status = call(elected, 'status')
            except Exception as status_error:
                leader_status = {'statusProbeError': f'{type(status_error).__name__}: {status_error}'}
            try:
                lagging_status = call(lagging, 'status')
            except Exception as status_error:
                lagging_status = {'statusProbeError': f'{type(status_error).__name__}: {status_error}'}
            raise AssertionError(
                f'lagging voter did not install compacted snapshot base {snapshot} '
                f'within 60s; leader={leader_status}; lagging={lagging_status}'
            ) from error
    from workflow.action_tests import verify_actions
    governed_action = verify_actions(request, token, leader, until, call, start, stop, lagging,
                                     decision_mcp, graph['id'], graph['version'], decision_graph['id'],
                                     decision_graph['version'], literal_definition['version'],
                                     multi_input_definition['version'], default_operation_definition['version'],
                                     order_binding['relation'], risk_field, review_status_field, failover_replay=focus_actions)
    if focus_actions:
        return governed_action
    assert b'<bpmn:extensionElements' not in decision_xml
    assert b'urn:raftdb:' not in decision_xml and b'sintri' not in decision_xml.lower()
    assert set(decision_package['bindings']) == {'ontology', 'tasks'}
    assert decision_package['bindings']['ontology'] == {'catalog': 'procurement', 'version': 'v1'}
    assert decision_package['bindings']['tasks'][0]['element'] == 'Eligibility'
    # Compare an uncommitted candidate table with the pinned table using the
    # same authorized event, ontology property, valid time and selected revision.
    candidate_rules = [
        {'when': {'risk': 'low'}, 'result': 'approve'},
        {'when': {'risk': 'high'}, 'result': 'approve'},
    ]
    candidate_args = {**preview_args, 'op': 'workflowDecisionCandidatePreview',
                      'candidateRules': candidate_rules}
    candidate_preview = request(candidate_args)
    assert candidate_preview['kind'] == 'candidate-rule-preview'
    assert candidate_preview['recorded'] == preview['recorded']
    assert candidate_preview['selectedRevision'] == source_evidence['selectedRevision']
    assert candidate_preview['baseline']['event'] == 'manual'
    assert candidate_preview['baseline']['nextStep'] == 'ManualReview'
    assert candidate_preview['candidate']['event'] == 'approve'
    assert candidate_preview['candidate']['nextStep'] == 'Approved'
    assert candidate_preview['candidate']['ruleSource'] == 'candidate'
    assert candidate_preview['candidate']['hitPolicy'] == 'unique'
    assert candidate_preview['candidate']['candidateRules'] == candidate_rules
    assert candidate_preview['comparison'] == {'outcomeChanged': False, 'eventChanged': True}
    assert request(candidate_args) == candidate_preview
    no_match_candidate = {**candidate_args, 'candidateRules': [
        {'when': {'risk': 'low'}, 'result': 'approve'}]}
    no_match_candidate_result = request(no_match_candidate)
    assert no_match_candidate_result['baseline']['event'] == 'manual'
    assert no_match_candidate_result['candidate']['outcome'] == 'no-match'
    assert no_match_candidate_result['candidate']['event'] is None
    assert no_match_candidate_result['comparison'] == {'outcomeChanged': True, 'eventChanged': True}
    invalid_event = {**candidate_args, 'candidateRules': [
        {'when': {'risk': 'high'}, 'result': 'unpublished-event'}]}
    request(invalid_event, status=404)
    unknown_condition = {**candidate_args, 'candidateRules': [
        {'when': {'not-an-input': 'high'}, 'result': 'approve'}]}
    request(unknown_condition, status=404)
    oversized_rules = {**candidate_args, 'candidateRules': [
        {'when': {'risk': str(index)}, 'result': 'approve'} for index in range(65)]}
    request(oversized_rules, status=400)
    oversized_table = {**candidate_args, 'candidateRules': [
        {'when': {'risk': 'x' * 240}, 'result': 'approve'} for _ in range(20)]}
    request(oversized_table, status=400)
    request(candidate_args, outside, 403)
    current_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': decision_scope['instance']})
    request({**preview_args, 'selectedRevision': current_state['asOfRevision'] + 1000000}, status=400)
    request({**candidate_args, 'selectedRevision': current_state['asOfRevision'] + 1000000}, status=400)
    missing_preview = request({**preview_args, 'selectedRevision': 0}, status=404)
    assert 'preview' not in missing_preview
    missing_candidate = request({**candidate_args, 'selectedRevision': 0}, status=404)
    assert 'candidate' not in missing_candidate

    # Direct-gateway candidate policy probes remain after the lagging peer
    # snapshot assertion above.
    submit('secIdentity', actor='root', subject='alice', value={'tenant': 'A', 'roles': ['writer']})
    request(candidate_args, status=404)
    submit('secIdentity', actor='root', subject='alice', value={
        'tenant': 'A', 'roles': ['writer', 'ontology-author', 'ontology-reviewer', 'ontology-publisher']})
    submit('secPolicy', actor='root', key='publication-WorkflowCase-history', value=None)
    request(candidate_args, status=404)
    submit('secPolicy', actor='root', key='publication-WorkflowCase-history', value={
        'effect': 'allow', 'action': 'history', 'role': 'writer', 'table': 'WorkflowCase', 'columns': '*'})
    submit('secPolicy', actor='root', key='publication-WorkflowDefinition-read', value=None)
    request(candidate_args, status=404)
    submit('secPolicy', actor='root', key='publication-WorkflowDefinition-read', value={
        'effect': 'allow', 'action': 'read', 'role': 'writer', 'table': 'WorkflowDefinition', 'columns': '*'})
    submit('secPolicy', actor='root', key='preview-hide-property-history', value={
        'effect': 'deny', 'action': 'history', 'subject': 'alice',
        'table': order_binding['relation'], 'columns': [risk_field]})
    hidden_candidate = request({**candidate_args, 'selectedRevision': no_match_correction['revision']}, status=404)
    assert 'candidate' not in hidden_candidate and 'baseline' not in hidden_candidate
    submit('secPolicy', actor='root', key='preview-hide-property-history', value=None)
    stop(elected, graceful=True)
    assert request(read) == definition and request(signal) == advanced
    assert request(governed_action['execute'], governed_action['actor']) == governed_action['receipt']
    assert request(governed_action['read'], governed_action['actor'])['state'] == 'committed'
    assert request(governed_action['decision_execute'], governed_action['actor']) == governed_action['decision_receipt']
    assert request(governed_action['decision_read'], governed_action['actor'])['state'] == 'committed'

    start(elected)
    # A bounded read-only migration preview uses its own simple linear definition.
    # This avoids changing the legacy publication fixture used by impact assertions.
    migration_source_xml = (
        b'<?xml version="1.0"?><bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL">'
        b'<bpmn:process id="MigrationFixture" isExecutable="true"/></bpmn:definitions>')
    migration_source = {'entry': 'migration.bpmn',
                        'files': {'migration.bpmn': base64.b64encode(migration_source_xml).decode()}}
    migration_steps = ['migration-start', 'migration-review', 'migration-approved']
    migration_graph = {'id': 'MigrationPreview', 'version': 'v1', 'initial': migration_steps[0],
        'steps': {migration_steps[0]: {'submit': migration_steps[1]},
                  migration_steps[1]: {'approve': migration_steps[2]},
                  migration_steps[2]: {}}}
    migration_package = {'format': 'raftdb-bpmn-bundle-v1', 'graph': migration_graph,
                         'source': migration_source}
    candidate(migration_package, 'migration-preview-v1', deploy_status=200)
    renamed_active_step = 'migration-review-v2'
    migration_target = json.loads(json.dumps(migration_package))
    migration_target['graph']['version'] = 'v2'
    migration_target['graph']['steps'] = {
        migration_steps[0]: {'submit': renamed_active_step},
        renamed_active_step: {'approve': migration_steps[2]},
        migration_steps[2]: {}
    }
    candidate(migration_target, 'migration-preview-v2', deploy_status=200)
    migration_case = {'tenant': 'A', 'definition': 'MigrationPreview', 'version': 'v1',
                      'instance': 'migration-preview-case'}
    request({'op': 'workflowStart', **migration_case, 'at': 150, 'ik': 'migration-preview-start'})
    request({'op': 'workflowSignal', **migration_case, 'at': 151, 'event': 'submit',
             'expected': 1, 'ik': 'migration-preview-enter'})
    migration_state_query = {'op': 'workflowState', 'tenant': 'A', 'instance': migration_case['instance']}
    migration_state = request(migration_state_query)
    migration_args = {
        'op': 'workflowMigrationPreview', 'tenant': 'A', 'instance': migration_case['instance'],
        'definition': 'MigrationPreview', 'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': migration_state['state']['instanceRevision'],
        'expectedDataRevision': migration_state['state']['dataRevision'],
        'steps': {migration_steps[1]: renamed_active_step,
                  migration_steps[2]: migration_steps[2]}
    }
    request({**migration_args, 'toVersion': 'v1'}, status=400)
    migration_preview = request(migration_args)
    assert migration_preview['ready'] is True, migration_preview
    assert migration_preview['activeStep'] == migration_steps[1], migration_preview
    assert migration_preview['targetActiveStep'] == renamed_active_step, migration_preview
    assert migration_preview['steps'] == migration_args['steps'], migration_preview
    assert migration_preview['checkpoint']['instanceRevision'] == migration_state['state']['instanceRevision']
    assert migration_preview['checkpoint']['dataRevision'] == migration_state['state']['dataRevision']
    assert migration_preview['observedRevision'] >= migration_preview['checkpoint']['dataRevision']
    # A newer read fence alone must not stale the retained case checkpoint.
    request(migration_state_query)
    same_checkpoint_preview = request(migration_args)
    assert same_checkpoint_preview['ready'] is True, same_checkpoint_preview
    # Masking the definition must suppress even a stale-state signal.
    submit('secPolicy', actor='root', key='migration-hide-definition', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice',
        'table': 'WorkflowDefinition', 'columns': ['definition']})
    hidden_migration = request({**migration_args,
                                'expectedInstanceRevision': migration_args['expectedInstanceRevision'] + 100},
                               status=404)
    assert migration_case['instance'] not in json.dumps(hidden_migration), hidden_migration
    submit('secPolicy', actor='root', key='migration-hide-definition', value=None)
    request({'op': 'workflowSignal', **migration_case, 'at': 152, 'event': 'approve',
             'expected': migration_state['state']['instanceRevision'], 'ik': 'migration-preview-advance'})
    stale_migration = request(migration_args)
    assert stale_migration == {'kind': 'workflow-migration-preview', 'ready': False,
                               'code': 'stale-case-checkpoint'}, stale_migration

    submit('secPolicy', actor='root', key='migration-proposal-write', value={
        'effect': 'allow', 'action': 'write', 'subject': 'alice',
        'table': 'WorkflowMigrationProposal', 'columns': '*'})
    submit('secPolicy', actor='root', key='migration-review-write', value={
        'effect': 'allow', 'action': 'write', 'subject': 'colleague',
        'table': 'WorkflowMigrationReview', 'columns': '*'})

    def migration_mapping():
        return {migration_steps[0]: migration_steps[0],
                migration_steps[1]: renamed_active_step,
                migration_steps[2]: migration_steps[2]}

    def migration_proposal(migration_id, instance):
        state = request({'op': 'workflowState', 'tenant': 'A', 'instance': instance})['state']
        return {'op': 'workflowMigrationPropose', 'tenant': 'A', 'migrationId': migration_id,
                'instance': instance, 'definition': 'MigrationPreview',
                'fromVersion': 'v1', 'toVersion': 'v2',
                'expectedInstanceRevision': state['instanceRevision'],
                'expectedDataRevision': state['dataRevision'], 'steps': migration_mapping()}

    apply_case = {'tenant': 'A', 'definition': 'MigrationPreview', 'version': 'v1',
                  'instance': 'migration-apply-case'}
    request({'op': 'workflowStart', **apply_case, 'at': 160, 'ik': 'migration-apply-start'})
    apply_proposal = migration_proposal('migration-approved-1', apply_case['instance'])
    proposed = request({**apply_proposal, 'ik': 'migration-proposal-create'})
    assert proposed['outcome'] == 'applied', proposed
    altered_proposal = {**apply_proposal, 'steps': {migration_steps[0]: migration_steps[0]}}
    altered = request({**altered_proposal, 'ik': 'migration-proposal-altered'}, status=409)
    assert altered['outcome'] == 'workflow-conflict', altered
    approve = {'op': 'workflowMigrationReview', 'tenant': 'A',
               'migrationId': 'migration-approved-1', 'decision': 'approve'}
    request({**approve, 'ik': 'migration-author-cannot-review'}, alice, 403)
    request({**apply_proposal, 'migrationId': 'migration-reviewer-cannot-author',
             'ik': 'migration-reviewer-cannot-author'}, colleague, 403)
    approved = request({**approve, 'ik': 'migration-independent-approval'}, colleague)
    assert approved['review']['reviewer'] == 'colleague', approved
    apply = {'op': 'workflowMigrationApply', 'tenant': 'A', 'migrationId': 'migration-approved-1'}
    request({**apply, 'ik': 'migration-author-cannot-apply'}, alice, 403)

    submit('secPolicy', actor='root', key='migration-review-revoked', value={
        'effect': 'deny', 'action': 'write', 'subject': 'colleague',
        'table': 'WorkflowMigrationReview', 'columns': '*'})
    request({**apply, 'ik': 'migration-review-access-revoked'}, colleague, 403)
    submit('secPolicy', actor='root', key='migration-review-revoked', value=None)
    submit('secPolicy', actor='root', key='migration-author-revoked', value={
        'effect': 'deny', 'action': 'write', 'subject': 'alice',
        'table': 'WorkflowMigrationProposal', 'columns': '*'})
    request({**apply, 'ik': 'migration-author-access-revoked'}, colleague, 403)
    submit('secPolicy', actor='root', key='migration-author-revoked', value=None)
    before_apply = request({'op': 'workflowState', 'tenant': 'A', 'instance': apply_case['instance']})['state']
    assert before_apply['version'] == 'v1' and before_apply['instanceRevision'] == 1, before_apply

    applied_migration = request({**apply, 'ik': 'migration-apply-commit'}, colleague)
    assert applied_migration['outcome'] == 'applied', applied_migration
    migration_receipt = applied_migration['migration']
    assert migration_receipt['author'] == 'alice' and migration_receipt['reviewer'] == 'colleague'
    assert migration_receipt['applyActor'] == 'colleague'
    assert migration_receipt['source']['version'] == 'v1'
    assert migration_receipt['target']['version'] == 'v2'
    assert migration_receipt['mapping'] == migration_mapping()
    assert migration_receipt['caseRevision'] == before_apply['instanceRevision'] + 1
    assert request({**apply, 'ik': 'migration-apply-commit'}, colleague) == applied_migration
    duplicate_apply = request({**apply, 'ik': 'migration-apply-second-key'}, colleague, 409)
    assert duplicate_apply['outcome'] == 'workflow-duplicate', duplicate_apply
    assert duplicate_apply['migration'] == migration_receipt, duplicate_apply
    migrated_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': apply_case['instance']})['state']
    assert migrated_state['version'] == 'v2' and migrated_state['state'] == migration_steps[0], migrated_state
    assert migrated_state['instanceRevision'] == migration_receipt['caseRevision'], migrated_state
    request({'op': 'workflowSignal', 'tenant': 'A', 'definition': 'MigrationPreview', 'version': 'v2',
             'instance': apply_case['instance'], 'at': 161, 'event': 'submit',
             'expected': migrated_state['instanceRevision'], 'ik': 'migration-v2-signal'})
    migrated_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': apply_case['instance']})['state']
    assert migrated_state['version'] == 'v2' and migrated_state['state'] == renamed_active_step, migrated_state
    assert migrated_state['instanceRevision'] == migration_receipt['caseRevision'] + 1, migrated_state

    stale_apply_case = {'tenant': 'A', 'definition': 'MigrationPreview', 'version': 'v1',
                        'instance': 'migration-stale-apply-case'}
    request({'op': 'workflowStart', **stale_apply_case, 'at': 170, 'ik': 'migration-stale-start'})
    stale_proposal = migration_proposal('migration-stale-1', stale_apply_case['instance'])
    request({**stale_proposal, 'ik': 'migration-stale-proposal'})
    stale_approve = {'op': 'workflowMigrationReview', 'tenant': 'A',
                     'migrationId': 'migration-stale-1', 'decision': 'approve'}
    request({**stale_approve, 'ik': 'migration-stale-review'}, colleague)
    request({'op': 'workflowSignal', **stale_apply_case, 'at': 171, 'event': 'submit',
             'expected': 1, 'ik': 'migration-stale-advance'})
    stale_apply = request({'op': 'workflowMigrationApply', 'tenant': 'A',
                           'migrationId': 'migration-stale-1', 'ik': 'migration-stale-commit'},
                          colleague, 409)
    assert stale_apply['outcome'] == 'workflow-conflict', stale_apply
    stale_state = request({'op': 'workflowState', 'tenant': 'A',
                           'instance': stale_apply_case['instance']})['state']
    assert stale_state['version'] == 'v1' and stale_state['instanceRevision'] == 2, stale_state

    # A reviewed, explicit opt-in can adopt new signal paths into a target-only terminal branch.
    # The source topology, mapped edges, task contracts and ontology pin remain unchanged.
    additive_source_steps = {
        'add-start': {'submit': 'add-review'},
        'add-review': {'approve': 'add-approved'},
        'add-approved': {}
    }
    additive_source_graph = {'id': 'MigrationAdditive', 'version': 'v1',
        'initial': 'add-start', 'steps': additive_source_steps}
    additive_source_package = {'format': 'raftdb-bpmn-bundle-v1',
        'graph': additive_source_graph, 'source': migration_source}
    candidate(additive_source_package, 'migration-additive-v1', deploy_status=200)
    additive_target_graph = {'id': 'MigrationAdditive', 'version': 'v2',
        'initial': 'add-start', 'steps': {
            'add-start': {'submit': 'add-review-v2'},
            'add-review-v2': {'approve': 'add-approved', 'escalate': 'add-escalated'},
            'add-approved': {},
            'add-escalated': {}
        }}
    additive_target_package = {'format': 'raftdb-bpmn-bundle-v1',
        'graph': additive_target_graph, 'source': migration_source}
    candidate(additive_target_package, 'migration-additive-v2', deploy_status=200)
    # Even with explicit opt-in, an additive path cannot reconnect to mapped behavior.
    additive_rejoin_graph = {'id': 'MigrationAdditive', 'version': 'v3',
        'initial': 'add-start', 'steps': {
            'add-start': {'submit': 'add-review-v2'},
            'add-review-v2': {'approve': 'add-approved', 'escalate': 'add-escalated'},
            'add-approved': {},
            'add-escalated': {'retry': 'add-approved'}
        }}
    additive_rejoin_package = {'format': 'raftdb-bpmn-bundle-v1',
        'graph': additive_rejoin_graph, 'source': migration_source}
    candidate(additive_rejoin_package, 'migration-additive-v3-rejoin', deploy_status=200)
    additive_case = {'tenant': 'A', 'definition': 'MigrationAdditive', 'version': 'v1',
                     'instance': 'migration-additive-case'}
    request({'op': 'workflowStart', **additive_case, 'at': 175, 'ik': 'migration-additive-start'})
    request({'op': 'workflowSignal', **additive_case, 'at': 176, 'event': 'submit',
             'expected': 1, 'ik': 'migration-additive-enter'})
    additive_state = request({'op': 'workflowState', 'tenant': 'A',
                              'instance': additive_case['instance']})['state']
    additive_mapping = {'add-review': 'add-review-v2', 'add-approved': 'add-approved'}
    additive_preview_args = {'op': 'workflowMigrationPreview', 'tenant': 'A',
        'instance': additive_case['instance'], 'definition': 'MigrationAdditive',
        'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': additive_state['instanceRevision'],
        'expectedDataRevision': additive_state['dataRevision'], 'steps': additive_mapping}
    no_opt_in = request(additive_preview_args)
    assert no_opt_in['ready'] is False and no_opt_in['code'] == 'incompatible-workflow-mapping', no_opt_in
    additive_preview = request({**additive_preview_args, 'allowAdditiveFlows': True})
    assert additive_preview['ready'] is True, additive_preview
    assert additive_preview['additiveSteps'] == ['add-escalated'], additive_preview
    rejected_rejoin = request({**additive_preview_args, 'toVersion': 'v3', 'allowAdditiveFlows': True})
    assert rejected_rejoin['ready'] is False
    assert rejected_rejoin['code'] == 'incompatible-workflow-mapping', rejected_rejoin

    additive_proposal = {'op': 'workflowMigrationPropose', 'tenant': 'A',
        'migrationId': 'migration-additive-1', 'instance': additive_case['instance'],
        'definition': 'MigrationAdditive', 'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': additive_state['instanceRevision'],
        'expectedDataRevision': additive_state['dataRevision'], 'steps': additive_mapping,
        'allowAdditiveFlows': True, 'ik': 'migration-additive-propose'}
    request(additive_proposal)
    additive_review = {'op': 'workflowMigrationReview', 'tenant': 'A',
        'migrationId': 'migration-additive-1', 'decision': 'approve',
        'ik': 'migration-additive-review'}
    request(additive_review, colleague)
    additive_apply = request({'op': 'workflowMigrationApply', 'tenant': 'A',
        'migrationId': 'migration-additive-1', 'ik': 'migration-additive-apply'}, colleague)
    assert additive_apply['outcome'] == 'applied', additive_apply
    assert additive_apply['migration']['allowAdditiveFlows'] is True
    assert additive_apply['migration']['additiveSteps'] == ['add-escalated']
    additive_migrated = request({'op': 'workflowState', 'tenant': 'A',
                                 'instance': additive_case['instance']})['state']
    assert additive_migrated['version'] == 'v2' and additive_migrated['state'] == 'add-review-v2'
    request({'op': 'workflowSignal', 'tenant': 'A', 'definition': 'MigrationAdditive',
        'version': 'v2', 'instance': additive_case['instance'], 'at': 177,
        'event': 'escalate', 'expected': additive_migrated['instanceRevision'],
        'ik': 'migration-additive-escalate'})
    additive_after = request({'op': 'workflowState', 'tenant': 'A',
                              'instance': additive_case['instance']})['state']
    assert additive_after['version'] == 'v2' and additive_after['state'] == 'add-escalated'

    # A separate migrated case retains the source's original mapped signal route.
    additive_mapped_case = {'tenant': 'A', 'definition': 'MigrationAdditive', 'version': 'v1',
                            'instance': 'migration-additive-mapped-case'}
    request({'op': 'workflowStart', **additive_mapped_case, 'at': 178,
             'ik': 'migration-additive-mapped-start'})
    request({'op': 'workflowSignal', **additive_mapped_case, 'at': 179, 'event': 'submit',
        'expected': 1, 'ik': 'migration-additive-mapped-enter'})
    additive_mapped_state = request({'op': 'workflowState', 'tenant': 'A',
        'instance': additive_mapped_case['instance']})['state']
    additive_mapped_proposal = {'op': 'workflowMigrationPropose', 'tenant': 'A',
        'migrationId': 'migration-additive-mapped-1', 'instance': additive_mapped_case['instance'],
        'definition': 'MigrationAdditive', 'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': additive_mapped_state['instanceRevision'],
        'expectedDataRevision': additive_mapped_state['dataRevision'], 'steps': additive_mapping,
        'allowAdditiveFlows': True, 'ik': 'migration-additive-mapped-propose'}
    request(additive_mapped_proposal)
    request({'op': 'workflowMigrationReview', 'tenant': 'A',
        'migrationId': 'migration-additive-mapped-1', 'decision': 'approve',
        'ik': 'migration-additive-mapped-review'}, colleague)
    mapped_apply = request({'op': 'workflowMigrationApply', 'tenant': 'A',
        'migrationId': 'migration-additive-mapped-1', 'ik': 'migration-additive-mapped-apply'}, colleague)
    assert mapped_apply['outcome'] == 'applied', mapped_apply
    mapped_state = request({'op': 'workflowState', 'tenant': 'A',
        'instance': additive_mapped_case['instance']})['state']
    request({'op': 'workflowSignal', 'tenant': 'A', 'definition': 'MigrationAdditive',
        'version': 'v2', 'instance': additive_mapped_case['instance'], 'at': 180,
        'event': 'approve', 'expected': mapped_state['instanceRevision'],
        'ik': 'migration-additive-mapped-approve'})
    mapped_after = request({'op': 'workflowState', 'tenant': 'A',
        'instance': additive_mapped_case['instance']})['state']
    assert mapped_after['version'] == 'v2' and mapped_after['state'] == 'add-approved', mapped_after

    migration_decision_steps = {
        'Start': {'enter': 'Eligibility'},
        'Eligibility': {'approve': 'Followup', 'manual': 'Rejected'},
        'Followup': {'approve': 'Done', 'manual': 'Rejected'},
        'Done': {}, 'Rejected': {},
    }
    migration_decision_steps_v2 = {
        'Start': {'enter': 'Eligibility'},
        'Eligibility': {'approve': 'FollowupV2', 'manual': 'Rejected'},
        'FollowupV2': {'approve': 'Done', 'manual': 'Rejected'},
        'Done': {}, 'Rejected': {},
    }
    def migration_decision_package(version):
        renamed = version == 'v2'
        graph_steps = migration_decision_steps_v2 if renamed else migration_decision_steps
        graph = {'id': 'MigrationDecision', 'version': version,
                 'initial': 'Start', 'steps': json.loads(json.dumps(graph_steps))}
        template = decision_package['bindings']['tasks'][0]
        task_steps = ['Eligibility', 'FollowupV2' if renamed else 'Followup']
        tasks = []
        for element in task_steps:
            task = json.loads(json.dumps(template))
            task['element'] = element
            task['operation']['rules'] = [
                {'when': {'risk': 'low'}, 'result': 'approve'},
                {'when': {'risk': 'high'}, 'result': 'manual'},
            ]
            tasks.append(task)
        return {'format': 'raftdb-bpmn-bundle-v1', 'graph': graph,
                'source': migration_source,
                'bindings': {'ontology': json.loads(json.dumps(decision_package['bindings']['ontology'])),
                             'tasks': tasks}}
    candidate(migration_decision_package('v1'), 'migration-decision-v1', deploy_status=200)
    candidate(migration_decision_package('v2'), 'migration-decision-v2', deploy_status=200)

    # A target that changes the mapped Eligibility task's decision contract is
    # published, but a live v1 case must fail closed at preview and stay pinned.
    changed_contract_v3 = migration_decision_package('v2')
    changed_contract_v3['graph']['version'] = 'v3'
    changed_contract_v3['bindings']['tasks'][0]['operation']['rules'][1]['result'] = 'approve'
    candidate(changed_contract_v3, 'migration-decision-contract-v3', deploy_status=200)
    contract_case = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v1',
                     'instance': 'migration-contract-case'}
    request({'op': 'workflowStart', **contract_case, 'at': 390,
             'ik': 'migration-contract-start'})
    request({'op': 'workflowSignal', **contract_case, 'at': 391, 'event': 'enter',
             'expected': 1, 'ik': 'migration-contract-enter'})
    contract_state_before = request({'op': 'workflowState', 'tenant': 'A',
                                     'instance': contract_case['instance']})['state']
    assert contract_state_before['version'] == 'v1' and contract_state_before['state'] == 'Eligibility', contract_state_before
    contract_preview = request({
        'op': 'workflowMigrationPreview', 'tenant': 'A', 'instance': contract_case['instance'],
        'definition': 'MigrationDecision', 'fromVersion': 'v1', 'toVersion': 'v3',
        'expectedInstanceRevision': contract_state_before['instanceRevision'],
        'expectedDataRevision': contract_state_before['dataRevision'],
        'steps': {'Eligibility': 'Eligibility', 'Followup': 'FollowupV2',
                  'Done': 'Done', 'Rejected': 'Rejected'}
    })
    assert contract_preview == {'kind': 'workflow-migration-preview', 'ready': False,
                                'code': 'incompatible-workflow-binding'}, contract_preview
    contract_state_after = request({'op': 'workflowState', 'tenant': 'A',
                                    'instance': contract_case['instance']})['state']
    assert contract_state_after == contract_state_before, (contract_state_before, contract_state_after)
    migration_order = {'op': 'secWrite', 'ik': 'migration-order-high',
        'changes': [{'op': 'set', 'table': order_binding['relation'], 'key': 'migration-order',
                     'from': 400, 'value': {'tenant': 'A', risk_field: 'high'}}]}
    request(migration_order)
    migration_cases = ('migration-facts-stay-v1', 'migration-facts-migrate-v2')
    for instance in migration_cases:
        scope = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v1', 'instance': instance}
        request({'op': 'workflowStart', **scope, 'at': 401, 'ik': f'{instance}-start'})
        request({'op': 'workflowSignal', **scope, 'at': 402, 'event': 'enter',
                 'expected': 1, 'ik': f'{instance}-enter'})
    corrected_fact = request({'op': 'secWrite', 'ik': 'migration-order-corrected',
        'changes': [{'op': 'set', 'table': order_binding['relation'], 'key': 'migration-order',
                     'from': 403, 'value': {'tenant': 'A', risk_field: 'low'}}]})
    migration_first_decisions = {}
    for instance in migration_cases:
        scope = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v1', 'instance': instance}
        result = request({'op': 'workflowDecision', **scope, 'at': 404, 'expected': 2,
                          'values': {'risk': {'entity': 'migration-order'}},
                          'ik': f'{instance}-decision-v1'})
        assert result['decision']['inputs'] == {'risk': 'low'}, result
        evidence = result['decision']['inputEvidence']['risk']
        assert evidence['recordingRevision'] == corrected_fact['revision'], result
        assert evidence['selectedRevision'] == result['revision'] - 1, result
        migration_first_decisions[instance] = result
    migrating_instance = migration_cases[1]
    migrating_scope = {'tenant': 'A', 'instance': migrating_instance}
    after_first_decision = request({'op': 'workflowState', **migrating_scope})['state']
    assert after_first_decision['version'] == 'v1' and after_first_decision['state'] == 'Followup', after_first_decision
    first_case_revision = after_first_decision['instanceRevision']
    first_decision_receipt = migration_first_decisions[migrating_instance]
    old_state_args = {'op': 'workflowState', 'tenant': 'A', 'instance': migrating_instance,
                      'revision': first_decision_receipt['revision']}
    old_state_before = request(old_state_args)['state']
    assert old_state_before['version'] == 'v1', old_state_before
    assert old_state_before['decision'] == first_decision_receipt['decision'], old_state_before

    decision_migration = {'op': 'workflowMigrationPropose', 'tenant': 'A',
        'migrationId': 'migration-decision-apply-1', 'instance': migrating_instance,
        'definition': 'MigrationDecision', 'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': after_first_decision['instanceRevision'],
        'expectedDataRevision': after_first_decision['dataRevision'],
        'steps': {'Followup': 'FollowupV2', 'Done': 'Done', 'Rejected': 'Rejected'}}
    request({**decision_migration, 'ik': 'migration-decision-propose'})
    decision_review = {'op': 'workflowMigrationReview', 'tenant': 'A',
                       'migrationId': 'migration-decision-apply-1', 'decision': 'approve'}
    request({**decision_review, 'ik': 'migration-decision-review'}, colleague)
    decision_apply = request({'op': 'workflowMigrationApply', 'tenant': 'A',
                              'migrationId': 'migration-decision-apply-1',
                              'ik': 'migration-decision-commit'}, colleague)
    assert decision_apply['outcome'] == 'applied', decision_apply
    migrated_decision_state = request({'op': 'workflowState', **migrating_scope})['state']
    assert migrated_decision_state['version'] == 'v2' and migrated_decision_state['state'] == 'FollowupV2', migrated_decision_state
    assert migrated_decision_state['instanceRevision'] == first_case_revision + 1, migrated_decision_state
    old_state_after = request(old_state_args)['state']
    assert old_state_after == old_state_before, old_state_after
    v2_scope = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v2',
                'instance': migrating_instance}
    second_decision = request({'op': 'workflowDecision', **v2_scope, 'at': 405,
        'expected': migrated_decision_state['instanceRevision'],
        'values': {'risk': {'entity': 'migration-order'}}, 'ik': 'migration-decision-v2'})
    assert second_decision['decision']['definition']['version'] == 'v2', second_decision
    assert second_decision['decision']['inputs'] == {'risk': 'low'}, second_decision
    second_state = request({'op': 'workflowState', 'tenant': 'A',
                            'instance': migrating_instance})['state']
    assert second_state['version'] == 'v2' and second_state['state'] == 'Done', second_state
    staying_instance = migration_cases[0]
    staying_state = request({'op': 'workflowState', 'tenant': 'A',
                             'instance': staying_instance})['state']
    assert staying_state['version'] == 'v1' and staying_state['state'] == 'Followup', staying_state
    v1_scope = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v1',
                'instance': staying_instance}
    staying_decision = request({'op': 'workflowDecision', **v1_scope, 'at': 405,
        'expected': staying_state['instanceRevision'],
        'values': {'risk': {'entity': 'migration-order'}}, 'ik': 'migration-stays-v1'})
    assert staying_decision['decision']['definition']['version'] == 'v1', staying_decision
    new_v2_case = {'tenant': 'A', 'definition': 'MigrationDecision', 'version': 'v2',
                   'instance': 'migration-new-v2-case'}
    request({'op': 'workflowStart', **new_v2_case, 'at': 410, 'ik': 'migration-new-v2-start'})
    assert request({'op': 'workflowState', 'tenant': 'A', 'instance': new_v2_case['instance']})['state']['version'] == 'v2'

    # The current graph engine caps each definition at 24 steps and 24
    # outgoing signals per step. Preview accepts the 24-node/512-edge boundary,
    # terminates across cycles, and fails closed at 513 edges.
    boundary_steps = [f'b{index:02d}' for index in range(24)]
    def edge_graph(version, extra_edge=False):
        graph_steps = {step: {} for step in boundary_steps}
        signals = 'abcdefghijklmnopqrstuvwx'
        graph_steps[boundary_steps[0]] = {
            signals[index]: target for index, target in enumerate(boundary_steps[1:])
        }
        edge_count = 23
        for index in range(1, 21):
            source = boundary_steps[index]
            graph_steps[source] = {
                signals[offset]: boundary_steps[(index + offset) % 24]
                for offset in range(24)
            }
            edge_count += 24
        graph_steps[boundary_steps[21]] = {
            signals[offset]: boundary_steps[(22 + offset) % 24]
            for offset in range(9 + int(extra_edge))
        }
        edge_count += 9 + int(extra_edge)
        assert edge_count == (513 if extra_edge else 512)
        return {'id': 'MigrationBoundary', 'version': version,
                'initial': boundary_steps[0], 'steps': graph_steps}
    boundary_graph = edge_graph('v1')
    boundary_package = {'format': 'raftdb-bpmn-bundle-v1', 'graph': boundary_graph,
                        'source': migration_source}
    candidate(boundary_package, 'migration-boundary-v1', deploy_status=200)
    boundary_v2 = json.loads(json.dumps(boundary_package))
    boundary_v2['graph']['version'] = 'v2'
    candidate(boundary_v2, 'migration-boundary-v2', deploy_status=200)
    boundary_v3 = json.loads(json.dumps(boundary_package))
    boundary_v3['graph'] = edge_graph('v3', extra_edge=True)
    over_edge_target = candidate(boundary_v3, 'migration-boundary-v3', deploy_status=200)
    assert over_edge_target['outcome'] == 'applied', over_edge_target
    node_overflow = json.loads(json.dumps(boundary_package))
    node_overflow['graph']['steps']['migration-step-24'] = {}
    rejected_nodes = candidate(node_overflow, 'migration-boundary-25-nodes')
    assert rejected_nodes.get('outcome') == 'workflow-invalid', rejected_nodes
    boundary_case = {'tenant': 'A', 'definition': 'MigrationBoundary', 'version': 'v1',
                     'instance': 'migration-boundary-case'}
    request({'op': 'workflowStart', **boundary_case, 'at': 300, 'ik': 'migration-boundary-start'})
    boundary_state = request({'op': 'workflowState', 'tenant': 'A', 'instance': boundary_case['instance']})
    boundary_args = {
        'op': 'workflowMigrationPreview', 'tenant': 'A', 'instance': boundary_case['instance'],
        'definition': 'MigrationBoundary', 'fromVersion': 'v1', 'toVersion': 'v2',
        'expectedInstanceRevision': boundary_state['state']['instanceRevision'],
        'expectedDataRevision': boundary_state['state']['dataRevision'],
        'steps': {step: step for step in boundary_steps}
    }
    boundary_preview = request(boundary_args)
    assert boundary_preview['ready'] is True and len(boundary_preview['steps']) == 24, boundary_preview
    over_edge_preview = request({**boundary_args, 'toVersion': 'v3'})
    assert over_edge_preview['ready'] is False and over_edge_preview['code'] == 'incompatible-workflow-mapping', over_edge_preview
    boundary_event = next(iter(boundary_graph['steps'][boundary_steps[0]]))
    request({'op': 'workflowSignal', **boundary_case, 'at': 301, 'event': boundary_event,
             'expected': boundary_state['state']['instanceRevision'], 'ik': 'migration-boundary-advance'})
    stale_boundary = request(boundary_args)
    assert stale_boundary == {'kind': 'workflow-migration-preview', 'ready': False,
                              'code': 'stale-case-checkpoint'}, stale_boundary

    print('PASS: large immutable BPMN publication, exact source and graph, minority retry and snapshot recovery')
    print('PASS: bound decision occurrence identity, same-key retry after leader loss, and receipt recovery')


if __name__ == '__main__':
    model, file = sys.argv[1:]
    source = Path(file)
    bundled = json.loads(subprocess.check_output([model, '--package', file, 'v1']))
    assert bundled['format'] == 'raftdb-bpmn-bundle-v1'
    assert bundled['graph'] == json.loads(subprocess.check_output([model, file, 'v1']))
    assert bundled['source']['entry'] == source.name
    assert base64.b64decode(bundled['source']['files'][source.name], validate=True) == source.read_bytes()
    print('PASS: validated BPMN package preserves the exact original bytes and executable graph')

