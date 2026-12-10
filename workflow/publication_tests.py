"""Verify immutable, chunked BPMN publication on the real authenticated cluster."""

import base64
import json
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
               'source': {'entry': 'approval.bpmn', 'files': {'approval.bpmn': base64.b64encode(xml).decode()}}}
    assert len(json.dumps(graph, separators=(',', ':')).encode()) > 511
    return payload, xml, steps, transitions


def verify_publication(api, submit, token, leader, until, call, start, stop):
    alice = token('alice')
    submit('secIdentity', actor='root', subject='outside', value={'tenant': 'B', 'roles': ['writer']})
    outside = token('outside')
    submit('secIdentity', actor='root', subject='colleague', value={'tenant': 'A', 'roles': ['writer']})
    colleague = token('colleague')
    for action in ('read', 'write', 'history'):
        for table in ('WorkflowDefinition', 'WorkflowCase'):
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

    def encoded(package):
        data = json.dumps(package, separators=(',', ':')).encode()
        return [data[i:i+96].hex() for i in range(0, len(data), 96)]

    manifest, xml, steps, transitions = package()
    graph = manifest['graph']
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
    lagging = next(i for i in range(3) if i != initial)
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
    request(deploy, outside, 403)
    elected = until(leader)
    remaining = next(i for i in range(3) if i not in (elected, lagging))
    commit = call(elected, 'status')['commit']
    stop(remaining)
    status, result = api(elected, deploy, alice)
    assert status == 503 and call(elected, 'status')['commit'] == commit, (status, result)
    start(remaining)
    deployed = request(deploy)
    assert request(deploy) == deployed and deployed['publicationRevision'] > commit
    assert request({**deploy, 'ik': 'pkg-repeat-ready'})['publicationRevision'] == deployed['publicationRevision']
    definition = request(read)
    assert definition['graph'] == graph and definition['publisher'] == 'alice'
    assert definition['bundle'] == manifest['source']
    assert base64.b64decode(definition['bundle']['files']['approval.bpmn'], validate=True) == xml
    request({**read, 'revision': deployed['publicationRevision'] - 1}, status=404)
    assert request({**read, 'revision': deployed['publicationRevision']}) == definition
    request(read, outside, 403)

    started = request({**case_begin, 'ik': 'pkg-start-under-definition'})
    signal = {'op': 'workflowSignal', **case, 'ik': 'pkg-first-step', 'at': 101, 'event': transitions[0], 'expected': 1}
    advanced = request(signal)
    state = {'op': 'workflowState', 'tenant': 'A', 'instance': case['instance']}
    assert request(state)['state']['state'] == steps[1]
    assert request({**state, 'revision': started['revision']})['state']['state'] == steps[0]
    elected = until(leader)
    snapshot = call(elected, 'compact')['base']
    assert snapshot >= advanced['revision']
    start(lagging)
    until(lambda: True if call(lagging, 'status')['base'] >= snapshot else None)
    stop(elected)
    assert request(read) == definition and request(signal) == advanced
    start(elected)
    print('PASS: large immutable BPMN publication, exact source and graph, minority retry and snapshot recovery')


if __name__ == '__main__':
    model, file = sys.argv[1:]
    source = Path(file)
    bundled = json.loads(subprocess.check_output([model, '--package', file, 'v1']))
    assert bundled['format'] == 'raftdb-bpmn-bundle-v1'
    assert bundled['graph'] == json.loads(subprocess.check_output([model, file, 'v1']))
    assert bundled['source']['entry'] == source.name
    assert base64.b64decode(bundled['source']['files'][source.name], validate=True) == source.read_bytes()
    print('PASS: validated BPMN package preserves the exact original bytes and executable graph')
