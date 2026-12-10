"""Verify authenticated memory append, historical correction and review on a real Raft cluster."""
import json
import os
from pathlib import Path
import subprocess

from ontology_catalog_tests import encoded_parts


def verify_memory(api, token, leader, until, call, start, stop, ca, first_gateway_port, *, mcp=False):
    root, writer, reviewer = (token(name) for name in ('root', 'alice', 'reviewer'))
    scope = {'tenant': 'A', 'catalog': 'memory', 'version': 'v1'}
    next_key = 0

    def request(body, credentials, expect=200):
        def attempt():
            node = leader()
            if node is None:
                return None
            status, value = api(node, body, credentials)
            if status == 503:
                return None
            assert status == expect, (body, status, value)
            return value

        return until(attempt)

    def write(op, credentials=root, expect=200, **fields):
        nonlocal next_key
        next_key += 1
        return request({'op': op, 'ik': f'memory-suite-{next_key}', **fields}, credentials, expect)

    def grant(key, role, action, table):
        write('secPolicy', key=key, value={
            'effect': 'allow', 'action': action, 'role': role, 'table': table, 'columns': '*'})

    write('secIdentity', subject='reviewer', value={'tenant': 'A', 'roles': ['reviewer']})
    write('secIdentity', subject='foreign', value={'tenant': 'B', 'roles': ['writer']})
    for role in ('writer', 'reviewer'):
        for action in ('read', 'history', 'write'):
            grant(f'{role}-note-{action}', role, action, 'OntologyMemoryNote')
            grant(f'{role}-proposal-{action}', role, action, 'OntologyMemoryProposal')
    grant('reviewer-approve', 'reviewer', 'write', 'OntologyMemoryReview')
    parts = encoded_parts({
        'classes': [{'id': 'decision', 'name': 'Decision'}, {'id': 'evidence', 'name': 'Evidence'}],
        'properties': [{'id': 'summary', 'class': 'decision', 'name': 'Summary', 'type': 'string'}],
        'relationships': [{'id': 'basis', 'name': 'Basis', 'source': 'decision', 'target': 'evidence'}],
        'rules': [],
    })
    write('ontologyDraft', **scope, draft='memory-v1', parts=len(parts), source='urn:memory:model')
    for index, chunk in enumerate(parts):
        write('ontologyPart', tenant='A', draft='memory-v1', index=index, hex=chunk)
    for op in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
        write(op, tenant='A', draft='memory-v1')
    evidence = verify_fenced_recall(api, leader, until, call, request, write, grant, root, writer, scope)
    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer', 'ontology-reader']})
    if mcp:
        def verify_mcp(node, mode):
            env = {**os.environ, 'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{first_gateway_port+node}',
                   'RAFTDB_HTTPS_CA': str(ca), 'RAFTDB_ACCESS_TOKEN': writer,
                   'RAFTDB_TEST_NOTE_EVIDENCE': json.dumps(evidence)}
            test = Path(__file__).parent / 'interfaces/mcp/memory-raft-test.mjs'
            subprocess.run(['node', test, mode], env=env, check=True, timeout=30)

        node = until(leader)
        followers = [i for i in range(3) if i != node]
        for follower in followers:
            stop(follower)
        verify_mcp(node, 'minority')
        for follower in followers:
            start(follower)
        verify_mcp(until(leader), 'quorum')
        print('PASS: MCP note appends and proposals distinguish minority uncertainty, pending and rejected operations')

    check_linked_failover = verify_linked_notes(request, write, grant, writer, reviewer, scope, evidence)
    append = {**scope, 'op': 'ontologyNoteAppend', 'note': 'decision7', 'text': 'Original',
              'source': 'urn:decision:first', 'from': 0, 'ik': 'memory-original'}
    note = {**scope, 'op': 'ontologyNoteGet', 'note': 'decision7', 'at': 50}
    request(append, token('foreign'), 403)
    first = request(append, writer)
    assert first['state'] == 'committed' and request(append, writer) == first
    before = request(note, writer)
    assert before['recordedBy'] == 'alice' and before['source'] == 'urn:decision:first'
    assert before['recordingRevision'] == first['revision']
    request({**append, 'text': 'Overwrite attempt'}, writer, 409)

    propose = {**append, 'op': 'ontologyNotePropose', 'text': 'Corrected', 'source': 'urn:decision:correction',
               'proposal': 'amend7', 'expected': first['revision'], 'from': 10, 'to': 100, 'ik': 'memory-amend'}
    pending = request(propose, writer)
    assert pending['state'] == 'pending' and request(propose, writer) == pending
    assert request(note, writer) == before
    read_proposal = {**scope, 'op': 'ontologyNoteProposalGet', 'proposal': 'amend7'}
    assert request(read_proposal, writer)['state'] == 'pending'
    review = {**read_proposal, 'op': 'ontologyNoteReview', 'ik': 'memory-approve', 'decision': 'approve'}
    request(review, writer, 403)
    accepted = request(review, reviewer)
    assert accepted['state'] == 'committed' and request(review, reviewer) == accepted
    assert request({**read_proposal, 'revision': pending['revision']}, reviewer)['state'] == 'pending'
    assert request(read_proposal, reviewer)['state'] == 'committed'
    assert request({**note, 'revision': first['revision']}, reviewer) == before
    now = request(note, reviewer)
    assert (now['text'], now['source'], now['recordedBy'], now['proposedBy']) == (
        'Corrected', 'urn:decision:correction', 'reviewer', 'alice')
    assert request({**note, 'at': 100}, reviewer) == before
    request({**propose, 'proposal': 'stale', 'ik': 'memory-stale'}, writer, 409)

    declined = {**propose, 'proposal': 'decline7', 'ik': 'memory-decline-proposal', 'expected': accepted['revision']}
    assert request(declined, writer)['state'] == 'pending'
    assert request({**review, 'proposal': 'decline7', 'ik': 'memory-decline', 'decision': 'reject'}, reviewer)['state'] == 'rejected'
    assert request(note, reviewer) == now
    write('secPolicy', key='hide-citation', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice',
        'table': 'OntologyMemoryNote', 'columns': ['source']})
    assert 'source' not in request(note, writer)
    write('secIdentity', subject='alice', value=None)
    request(note, writer, 403)
    request(append, writer, 403)
    live = until(leader)
    stop(live)
    until(leader)
    assert request(review, reviewer) == accepted
    assert request(note, reviewer) == now
    check_linked_failover()
    start(live)
    print('PASS: committed note receipts, pending corrections, policy review, valid and recording history, live revocation and leader failover')


def verify_fenced_recall(api, leader, until, call, request, write, grant, root, writer, scope):
    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer', 'ontology-reader']})
    for role, actions in [('security-admin', ('read', 'write')), ('writer', ('read', 'history'))]:
        for action in actions:
            grant(f'recall-{role}-{action}', role, action, '*')
    legacy = 'memoryDecision'
    row = {'tenant': 'A', 'body': 'Approve order with signed receipt'}
    previous = write('secWrite', changes=[
        {'op': 'set', 'table': legacy, 'key': 'approve-7', 'from': 0, 'value': row},
    ])['revision']
    mapping = encoded_parts({'decision': {'relation': legacy, 'fields': {'summary': 'body'}}})
    draft = {'tenant': 'A', 'draft': 'memory-recall'}
    write('ontologySchemaDraft', **{**scope, **draft}, parts=len(mapping))
    for index, value in enumerate(mapping):
        write('ontologySchemaPart', **draft, index=index, hex=value)
    schema = request({'op': 'ontologySchemaPreview', **draft}, root)
    adopted = write('ontologySchemaApply', **draft, base=schema['base'])['schemaRevision']
    evidence_table = schema['classes']['evidence']['relation']
    write('secWrite', changes=[
        {'op': 'set', 'table': evidence_table, 'key': 'receipt-7', 'from': 0, 'value': {'tenant': 'A'}},
    ])
    assertion = write('ontologyAssert', **scope, predicate='basis', assertion='approval-receipt',
                      subject='approve-7', object='receipt-7', source='urn:evidence:signed-receipt',
                      **{'from': 5, 'to': 30})
    recall = {'op': 'ontologyRecall', **scope, 'classId': 'decision', 'key': 'approve-7',
              'evidencePredicate': 'basis', 'at': 25, 'revision': assertion['revision']}
    underlying = {'op': 'query', 'plan': {'op': 'scan', 'table': legacy, 'key': 'approve-7'},
                  'at': 25, 'revision': previous}
    assert request(underlying, writer)['rows'][0]['values'] == row
    assert previous < adopted
    request({**recall, 'revision': previous}, writer, 404)
    note_only = request({**recall, 'revision': adopted}, writer)
    assert note_only['facts'][0]['properties'] == {'summary': row['body']} and note_only['assertions'] == []
    elected = until(leader)
    before = call(elected, 'status')['commit']
    status, note = api(elected, recall, writer)
    after = call(elected, 'status')['commit']
    assert status == 200 and after == before+1, (status, before, after, note)
    assert note['kind'] == 'asserted' and note['mode'] == 'snapshot' and note['revision'] == assertion['revision']
    assert note['facts'] == [{'validFrom': 25, 'validTo': 26, 'properties': {'summary': row['body']}}]
    citation, = note['assertions']
    assert (citation['validFrom'], citation['validTo']) == (25, 26)
    assert (citation['values']['object'], citation['values']['source'], citation['values']['recordingRevision']) == (
        'receipt-7', 'urn:evidence:signed-receipt', assertion['revision'])
    request({**recall, 'classId': 'evidence'}, writer, 404)
    assert request({**recall, 'at': 30}, writer)['assertions'] == []
    write('secPolicy', key='recall-source-mask', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'OntologyAssertions',
        'columns': ['source', 'recordingRevision']})
    masked, = request(recall, writer)['assertions']
    assert 'source' not in masked['values'] and 'recordingRevision' not in masked['values']
    write('secPolicy', key='recall-source-mask', value=None)
    write('secPolicy', key='recall-endpoint-mask', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'OntologyEndpointKeys',
        'columns': ['entityKey'], 'where': {'field': 'entityKey', 'equals': 'receipt-7'}})
    assert request(recall, writer)['assertions'] == []
    write('secPolicy', key='recall-endpoint-mask', value=None)
    write('secPolicy', key='recall-note-history-mask', value={
        'effect': 'deny', 'action': 'history', 'subject': 'alice', 'table': legacy, 'columns': '*'})
    hidden = request(recall, writer)
    assert hidden['facts'] == [] and hidden['assertions'] == []
    write('secPolicy', key='recall-note-history-mask', value=None)
    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer']})
    assert request(underlying, writer)['rows'][0]['values'] == row
    request(recall, writer, 403)
    print('PASS: one-fence ontology recall, adopted-time class binding, pinned source references and live policy redaction')
    return {'assertion': 'approval-receipt', 'at': 25, 'revision': assertion['revision']}


def verify_linked_notes(request, write, grant, writer, reviewer, scope, evidence):
    append = {**scope, 'op': 'ontologyNoteAppend', 'note': 'linked-decision', 'text': 'Review complete',
              'source': 'urn:note:review', 'from': 0, 'evidence': evidence, 'ik': 'linked-note-0001'}
    note = {**scope, 'op': 'ontologyNoteGet', 'note': append['note'], 'at': 25}
    for label, rejected in [('missing', {**evidence, 'assertion': 'unavailable-assertion'}),
                            ('expired', {**evidence, 'at': 30}),
                            ('future', {**evidence, 'revision': 9_000_000_000_000_000})]:
        denial = request({**append, 'evidence': rejected, 'ik': f'linked-rejected-{label}'}, writer, 403)
        assert denial['outcome'] == 'rejected: authorization denied'
    request(note, writer, 404)
    first = request(append, writer)
    assert first['state'] == 'committed' and request(append, writer) == first
    original = request(note, writer)
    assert original['recordedBy'] == 'alice' and original['recordingRevision'] == first['revision']
    cited = original['evidence']
    assert (cited['at'], cited['revision'], cited['assertion']['assertion']) == (
        evidence['at'], evidence['revision'], evidence['assertion'])
    assert cited['assertion']['source'] == 'urn:evidence:signed-receipt'
    assert cited['assertion']['recordedBy'] == 'root'

    corrected = write('ontologyAssert', **scope, assertion=evidence['assertion'], predicate='basis',
                      subject='approve-7', object='receipt-7', source='urn:evidence:revised',
                      **{'from': 20, 'to': 30})['revision']
    newer = {**evidence, 'revision': corrected}
    assert request(note, writer) == original
    proposal = {**append, 'op': 'ontologyNotePropose', 'proposal': 'linked-correction', 'text': 'Reviewed again',
                'source': 'urn:note:reviewed', 'expected': first['revision'], 'from': 20, 'to': 30,
                'evidence': newer, 'ik': 'linked-note-0002'}
    pending = request(proposal, writer)
    assert pending['state'] == 'pending' and request(proposal, writer) == pending
    get_proposal = {**scope, 'op': 'ontologyNoteProposalGet', 'proposal': proposal['proposal']}
    staged = request(get_proposal, writer)
    assert staged['evidence']['assertion']['source'] == 'urn:evidence:revised'
    assert request(note, writer) == original
    assert 'evidence' not in request(get_proposal, reviewer)
    review = {**get_proposal, 'op': 'ontologyNoteReview', 'decision': 'approve', 'ik': 'linked-note-review'}
    request({**review, 'ik': 'linked-review-no-evidence-access'}, reviewer, 403)
    write('secIdentity', subject='reviewer', value={'tenant': 'A', 'roles': ['reviewer', 'ontology-reader']})
    for action in ('read', 'history'):
        grant(f'linked-reviewer-{action}', 'reviewer', action, '*')
    write('secPolicy', key='link-review-column-mask', value={
        'effect': 'deny', 'action': 'read', 'subject': 'reviewer', 'table': 'OntologyMemoryProposal',
        'columns': ['evidence']})
    assert 'evidence' not in request(get_proposal, reviewer)
    request({**review, 'ik': 'linked-review-no-proposal-evidence'}, reviewer, 403)
    write('secPolicy', key='link-review-column-mask', value=None)
    accepted = request(review, reviewer)
    assert accepted['state'] == 'committed' and request(review, reviewer) == accepted
    current = request(note, reviewer)
    assert (current['recordedBy'], current['proposedBy']) == ('reviewer', 'alice')
    assert current['evidence']['assertion']['source'] == 'urn:evidence:revised'
    historical = {**note, 'revision': first['revision']}
    assert request(historical, reviewer) == original

    history = {**scope, 'op': 'ontologyNoteHistory', 'note': note['note'], 'from': 10, 'to': 40}
    old_history = request({**history, 'revision': first['revision']}, reviewer)
    assert old_history == {**scope, 'note': note['note'], 'from': 10, 'to': 40,
                           'revision': first['revision'], 'rows': [
                               {'validFrom': 10, 'validTo': 40, 'note': original}], 'nextFrom': None}
    at_correction = {**history, 'revision': accepted['revision']}
    known = request(at_correction, reviewer)
    assert known['rows'] == [
        {'validFrom': 10, 'validTo': 20, 'note': original},
        {'validFrom': 20, 'validTo': 30, 'note': current},
        {'validFrom': 30, 'validTo': 40, 'note': original},
    ] and known['nextFrom'] is None
    page = request({**at_correction, 'limit': 2}, reviewer)
    assert page['rows'] == known['rows'][:2] and page['nextFrom'] == 30
    rest = request({**at_correction, 'from': page['nextFrom']}, reviewer)
    assert rest['rows'] == known['rows'][2:] and rest['revision'] == page['revision'] and rest['nextFrom'] is None
    open_end = request({**at_correction, 'from': 30, 'to': None, 'limit': 1}, reviewer)
    assert open_end['rows'] == [{'validFrom': 30, 'validTo': None, 'note': original}]
    assert open_end['to'] is None and open_end['nextFrom'] is None
    for bad in ({'from': 40}, {'limit': 129}, {'revision': 9_000_000_000_000_000}):
        request({**history, **bad}, reviewer, 400)
    assert request({**history, 'note': 'missing-note'}, reviewer)['rows'] == []

    def history_mask(text):
        write('secPolicy', key='link-note-history-mask', value={
            'effect': 'deny', 'action': 'history', 'subject': 'alice', 'table': 'OntologyMemoryNote',
            'columns': '*', **({'where': {'field': 'text', 'equals': text}} if text else {})})

    history_mask(current['text'])
    first_visible = request({**at_correction, 'limit': 1}, writer)
    assert first_visible['rows'] == known['rows'][:1] and first_visible['nextFrom'] == 20
    second_visible = request({**at_correction, 'from': first_visible['nextFrom'], 'limit': 1}, writer)
    assert second_visible['rows'] == known['rows'][2:] and second_visible['nextFrom'] is None
    history_mask(original['text'])
    only_visible = request({**at_correction, 'limit': 1}, writer)
    assert only_visible['rows'] == known['rows'][1:2] and only_visible['nextFrom'] is None
    history_mask(None)
    withheld = request(at_correction, writer)
    assert withheld['rows'] == [] and withheld['nextFrom'] is None
    assert request({key: value for key, value in note.items() if key != 'at'}, writer)['text'] == original['text']
    write('secPolicy', key='link-note-history-mask', value=None)

    inherited = {key: value for key, value in proposal.items() if key != 'evidence'}
    inherited.update({'proposal': 'linked-retained', 'expected': accepted['revision'], 'ik': 'linked-keep-pointer'})
    assert request(inherited, writer)['state'] == 'pending'
    stored = request({**get_proposal, 'proposal': inherited['proposal']}, reviewer)
    assert stored['evidence'] == current['evidence']

    write('secPolicy', key='link-paper-mask', value={
        'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'OntologyAssertions',
        'columns': ['source', 'recordingRevision']})
    masked = request(note, writer)['evidence']['assertion']
    assert 'source' not in masked and 'recordingRevision' not in masked and masked['object'] == 'receipt-7'
    write('secPolicy', key='link-endpoint-mask', value={
        'effect': 'deny', 'action': 'history', 'subject': 'alice', 'table': 'OntologyEndpointKeys',
        'columns': ['entityKey'], 'where': {'field': 'entityKey', 'equals': 'receipt-7'}})
    for selected in (note, historical, get_proposal):
        redacted = request(selected, writer)
        assert 'evidence' not in redacted and 'approval-receipt' not in json.dumps(redacted)
    redacted_history = request(at_correction, writer)
    assert len(redacted_history['rows']) == 3 and 'approval-receipt' not in json.dumps(redacted_history)
    assert all('evidence' not in row['note'] for row in redacted_history['rows'])
    for key in ('link-paper-mask', 'link-endpoint-mask'):
        write('secPolicy', key=key, value=None)
    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer']})
    assert 'evidence' not in request(note, writer)
    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer', 'ontology-reader']})
    assert request(note, writer)['evidence'] == current['evidence']

    unlink = {**inherited, 'proposal': 'linked-unlink', 'evidence': None, 'ik': 'linked-remove-pointer'}
    assert request(unlink, writer)['state'] == 'pending'
    removal = request({**review, 'proposal': 'linked-unlink', 'ik': 'linked-remove-review'}, reviewer)
    assert removal['state'] == 'committed' and 'evidence' not in request(note, reviewer)
    assert request(historical, reviewer) == original
    assert request(at_correction, reviewer) == known
    latest = request(history, reviewer)
    assert latest['revision'] >= removal['revision']
    assert 'evidence' not in latest['rows'][1]['note'] and latest['rows'][0]['note'] == original

    def after_failover():
        assert request(historical, reviewer) == original
        assert 'evidence' not in request(note, reviewer)
        assert request(at_correction, reviewer) == known
        print('PASS: saved MCP note citations, authorized review, bitemporal evidence, live redaction and failover')
        print('PASS: paged saved-note history, clipped effective intervals, pinned provenance and current permissions')

    return after_failover
