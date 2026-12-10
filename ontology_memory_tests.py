"""Verify authenticated memory append, historical correction and review on a real Raft cluster."""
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
    parts = encoded_parts({'classes': [{'id': 'decision', 'name': 'Decision'}],
                           'properties': [], 'relationships': [], 'rules': []})
    write('ontologyDraft', **scope, draft='memory-v1', parts=len(parts), source='urn:memory:model')
    for index, chunk in enumerate(parts):
        write('ontologyPart', tenant='A', draft='memory-v1', index=index, hex=chunk)
    for op in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
        write(op, tenant='A', draft='memory-v1')
    if mcp:
        def verify_mcp(node, mode):
            env = {**os.environ, 'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{first_gateway_port+node}',
                   'RAFTDB_HTTPS_CA': str(ca), 'RAFTDB_ACCESS_TOKEN': writer}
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
    start(live)
    print('PASS: committed note receipts, pending corrections, policy review, valid and recording history, live revocation and leader failover')
