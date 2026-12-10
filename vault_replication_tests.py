"""Verify encrypted version publication using trusted input and fenced HTTPS metadata."""

import json
import select
import sqlite3
import subprocess


def verify_vault(api, token, leader, until, call, start, stop, directory, fixture, gateway_port):
    root = token('root')
    writer = token('alice')
    counter = 700000

    def commit(op, *, expect='applied', **fields):
        nonlocal counter
        counter += 1
        node = until(leader)
        command = json.dumps({'op': op, 'ts': counter, **fields}, separators=(',', ':'))
        assert call(node, f'submit {counter} {command}') == {'accepted': counter}
        receipt = until(lambda: call(node, f'receipt {counter}'))
        assert receipt['outcome'] == expect, receipt
        return receipt['revision']

    def request(command, credentials=writer, expected=200):
        def attempt():
            node = leader()
            if node is None:
                return None
            status, body = api(node, command, credentials)
            if status == 503:
                return None
            assert status == expected, (status, body)
            return body

        return until(attempt)

    def metadata(version, credentials=writer, expected=200, **extra):
        return request({'op': 'vaultMetadata', 'cluster': 'demo-cluster', 'tenant': 'A',
                        'resource': 'signing-test', 'version': version, **extra}, credentials, expected)

    for action in ('read', 'write', 'history'):
        commit('secPolicy', actor='root', key='vault-'+action, value={
            'effect': 'allow', 'action': action, 'role': 'writer', 'table': 'VaultCiphertext', 'columns': '*'})
    commit('secIdentity', actor='root', subject='outside', value={'tenant': 'B', 'roles': ['writer']})
    envelope1 = subprocess.check_output([fixture, '--fixture', 'demo-cluster', '1'], text=True).strip()
    envelope2 = subprocess.check_output([fixture, '--fixture', 'demo-cluster', '2'], text=True).strip()
    foreign = subprocess.check_output([fixture, '--fixture', 'other-cluster', '3'], text=True).strip()
    assert len(envelope1) > 511 and len(envelope2) > 511

    def stage(version, envelope, draft, **options):
        body = {'actor': 'alice', 'tenant': 'A', 'draft': draft}
        commit('vaultDraft', **body, cluster='demo-cluster', resource='signing-test',
               version=version, bytes=len(envelope)//2, ik=f'vault-{draft}-begin', **options)
        return body, [envelope[at:at+160] for at in range(0, len(envelope), 160)]

    def upload(body, chunks):
        for index in reversed(range(len(chunks))):
            commit('vaultPart', **body, index=index, hex=chunks[index], ik=f'vault-{body["draft"]}-part-{index}')

    def replacement(envelope, base, provider_version='fixture-2'):
        return subprocess.check_output([fixture, '--fixture-rewrap', str(base), provider_version],
                                       input=envelope + '\n', text=True).strip()

    def host_request(delivery, completion_key, provider, **options):
        return {
            'origin': f'https://127.0.0.1:{gateway_port + until(leader)}',
            'ca': str(directory/'ca.pem'), 'token': provider,
            'identity': {'tenant': 'A', 'cluster': 'demo-cluster', 'resource': 'signing-test', 'version': 1},
            'subject': delivery['subject'], 'accessKey': delivery['accessKey'],
            'accessRevision': delivery['accessRevision'], 'completionKey': completion_key, **options,
        }

    def host_retrieve(configuration):
        result = subprocess.run([fixture, '--fixture-retrieve'], input=json.dumps(configuration) + '\n',
                                text=True, capture_output=True, check=True, timeout=30)
        assert 'synthetic credential' not in result.stdout and 'synthetic credential' not in result.stderr
        return json.loads(result.stdout)

    draft, chunks = stage(1, envelope1, 'draft-1')
    metadata(1, expected=404)
    commit('vaultPublish', **draft, ik='vault-incomplete', expect='rejected: vault envelope conflict')
    upload(draft, chunks)
    original = commit('vaultPublish', **draft, ik='vault-publish-1')
    commit('vaultPublish', **draft, ik='vault-publish-1')
    first = metadata(1)
    assert first['recordingRevision'] == original and first['keyVersion'] == 'fixture-1'
    assert first['owner'] == 'alice' and first['state'] == 'enabled'
    assert 'hex' not in first and 'ciphertext' not in first
    metadata(1, token('outside'), expected=404)
    metadata(1, root, expected=404)
    metadata(1, expected=404, revision=original-1)
    rejected = {**draft, 'actor': 'outside'}
    commit('vaultPublish', **rejected, ik='vault-wrong-actor', expect='rejected: authorization denied')
    replacement1 = replacement(envelope1, original)
    assert len(replacement1) < len(envelope1)
    commit('vaultDraft', actor='alice', tenant='A', draft='rewrap-denied', cluster='demo-cluster',
           resource='signing-test', version=1, bytes=len(replacement1)//2, rewrap=original,
           ik='vault-rewrap-denied', expect='rejected: authorization denied')
    commit('secPolicy', actor='root', key='vault-rewrap', value={
        'effect': 'allow', 'action': 'write', 'role': 'writer', 'table': 'VaultRewrap', 'columns': '*'})

    initial_leader = until(leader)
    follower = next(i for i in range(3) if i != initial_leader)
    stop(follower)
    try:
        expiry = 4102444800000
        draft, chunks = stage(2, envelope2, 'draft-2', expires=expiry)
        upload(draft, chunks)
        second = commit('vaultPublish', **draft, ik='vault-publish-2')
        assert metadata(2)['recordingRevision'] == second
        assert metadata(2, at=expiry-1)['state'] == 'enabled'
        assert metadata(2, at=expiry)['state'] == 'expired'
        assert metadata(1) == first
        draft, wrap_chunks = stage(1, replacement1, 'rewrap-1', rewrap=original)
        upload(draft, wrap_chunks)
        rotated = commit('vaultPublish', **draft, ik='vault-rewrap-publish')
        metadata1 = metadata(1)
        assert metadata1['keyVersion'] == 'fixture-2' and metadata1['envelopeRevision'] == rotated
        assert metadata1['recordingRevision'] == original and metadata1['stateRevision'] == original
        assert metadata1['draft'] == first['draft'] and metadata1['bytes'] == first['bytes']
        assert metadata1['rewrapDraft'] == 'rewrap-1' and metadata1['rewrapBytes'] == len(replacement1)//2
        commit('vaultPublish', **draft, ik='vault-rewrap-retry')
        assert metadata(1) == metadata1
        draft, wrap_chunks = stage(1, replacement1, 'rewrap-stale', rewrap=original)
        upload(draft, wrap_chunks)
        commit('vaultPublish', **draft, ik='vault-rewrap-stale', expect='rejected: vault envelope conflict')
        wrong_base = replacement(envelope1, original, 'fixture-3')
        draft, wrap_chunks = stage(1, wrong_base, 'rewrap-wrong-base', rewrap=rotated)
        upload(draft, wrap_chunks)
        commit('vaultPublish', **draft, ik='vault-rewrap-wrong-base', expect='rejected: vault envelope conflict')
        copied_key = replacement(foreign, rotated, 'fixture-3')
        draft, wrap_chunks = stage(1, copied_key, 'rewrap-foreign', rewrap=rotated)
        upload(draft, wrap_chunks)
        commit('vaultPublish', **draft, ik='vault-rewrap-foreign', expect='rejected: vault envelope conflict')
        assert metadata(1) == metadata1
        draft, chunks = stage(3, foreign, 'foreign')
        upload(draft, chunks)
        commit('vaultPublish', **draft, ik='vault-foreign-bind', expect='rejected: vault envelope conflict')
        metadata(3, expected=404)
        active = [node for node in range(3) if node != follower]
        floors = []
        for node in active:
            until(lambda: call(node, 'status')['applied'] >= rotated or None)
            floors.append(call(node, 'compact')['base'])
        floor = min(floors)
        assert floor >= rotated, floors
    finally:
        start(follower)

    until(lambda: call(follower, 'status')['base'] >= floor or None)
    current = until(leader)
    stop(current)
    assert metadata(2)['recordingRevision'] == second
    assert metadata(1, revision=original) == first
    assert metadata(1) == metadata1
    change = {'actor': 'alice', 'tenant': 'A', 'cluster': 'demo-cluster', 'resource': 'signing-test', 'version': 1}
    access = {'op': 'vaultAccess', 'tenant': 'A', 'cluster': 'demo-cluster', 'resource': 'signing-test',
              'version': 1, 'expected': original, 'purpose': 'client-retrieval', 'ik': 'vault-access-1'}
    audit = {'op': 'vaultAccessGet', 'tenant': 'A', 'subject': 'alice', 'accessKey': access['ik']}
    request(access, expected=403)
    for action, table in [('write', 'VaultRetrieval'), ('read', 'VaultAudit'), ('history', 'VaultAudit')]:
        commit('secPolicy', actor='root', key=table+'-'+action, value={
            'effect': 'allow', 'action': action, 'role': 'writer', 'table': table, 'columns': '*'})
    request(access, token('outside'), 403)
    rewrap_audit = {'op': 'vaultRewrapGet', 'tenant': 'A', 'draft': 'rewrap-1'}
    request({**rewrap_audit, 'revision': rotated-1}, expected=404)
    request(rewrap_audit, token('outside'), 404)
    audit_rotate = request(rewrap_audit)
    assert audit_rotate['envelopeRevision'] == rotated and audit_rotate['priorEnvelopeRevision'] == original
    assert audit_rotate['actor'] == 'alice' and audit_rotate['stateRevision'] == original
    assert audit_rotate['priorKeyVersion'] == 'fixture-1' and audit_rotate['keyVersion'] == 'fixture-2'
    assert 'ciphertext' not in audit_rotate and 'plaintext' not in audit_rotate
    with_access = request({**access, 'ik': 'vault-access-granted'})
    audit['accessKey'] = 'vault-access-granted'
    assert with_access['state'] == 'authorized'
    assert request({**access, 'ik': 'vault-access-granted'}) == with_access
    entry = request(audit)
    assert entry['actor'] == 'alice' and entry['purpose'] == 'client-retrieval'
    assert entry['stateRevision'] == original and entry['accessRevision'] == with_access['accessRevision']
    assert entry['envelopeRevision'] == rotated and entry['keyVersion'] == 'fixture-2'
    assert 'ciphertext' not in entry and 'plaintext' not in entry
    request(audit, token('outside'), 404)
    grant = {'effect': 'allow', 'action': 'read', 'role': 'vault-provider', 'table': 'VaultProvider', 'columns': '*'}
    commit('secIdentity', actor='root', subject='key-broker', value={'tenant': 'A', 'roles': ['vault-provider']})
    broker = token('key-broker')
    delivery = {'op': 'vaultEnvelopeGet', 'tenant': 'A', 'subject': 'alice', 'accessKey': audit['accessKey'],
                'accessRevision': with_access['accessRevision']}
    request(delivery, broker, 404)
    commit('secPolicy', actor='root', key='vault-provider', value=grant)
    request(delivery, expected=404)
    request(delivery, token('outside'), 404)
    request({**delivery, 'accessRevision': original}, broker, 404)
    request({**delivery, 'revision': rotated}, broker, 400)
    envelope = request(delivery, broker)
    assert envelope['accessRevision'] == with_access['accessRevision'] and envelope['envelopeRevision'] == rotated
    assert envelope['keyVersion'] == 'fixture-2' and envelope['term'] > 0
    assert b'synthetic credential only used by the vault fixture' not in bytes.fromhex(envelope['record'])
    subprocess.run([fixture, '--fixture-open'], input=envelope['record'] + '\n', text=True, check=True)
    check = request({**delivery, 'check': True}, broker)
    assert check['term'] == envelope['term'] and check['fenceRevision'] > envelope['fenceRevision']
    assert check['envelopeRevision'] == rotated and 'record' not in check
    commit('secPolicy', actor='root', key='VaultRetrieval-write', value=None)
    request({**delivery, 'check': True}, broker, 404)
    commit('secPolicy', actor='root', key='VaultRetrieval-write', value={
        'effect': 'allow', 'action': 'write', 'role': 'writer', 'table': 'VaultRetrieval', 'columns': '*'})
    draft, wrap_chunks = stage(1, replacement(envelope1, rotated, 'fixture-3'), 'rewrap-2', rewrap=rotated)
    upload(draft, wrap_chunks)
    rotated_again = commit('vaultPublish', **draft, ik='vault-rewrap-again')
    request(delivery, broker, 404)
    later_access = request({**access, 'ik': 'vault-access-after-rewrap'})
    later_delivery = {**delivery, 'accessKey': 'vault-access-after-rewrap', 'accessRevision': later_access['accessRevision']}
    envelope = request(later_delivery, broker)
    assert envelope['keyVersion'] == 'fixture-3' and envelope['envelopeRevision'] == rotated_again
    subprocess.run([fixture, '--fixture-open'], input=envelope['record'] + '\n', text=True, check=True)
    completion = {**later_delivery, 'op': 'vaultAccessComplete', 'envelopeRevision': rotated_again,
                  'outcome': 'opened', 'ik': 'vault-open-complete'}
    denied_completion = {**completion, 'ik': 'vault-open-denied'}
    request(denied_completion, broker, 403)
    commit('secPolicy', actor='root', key='vault-provider-completion', value={
        'effect': 'allow', 'action': 'write', 'role': 'vault-provider',
        'table': 'VaultProviderCompletion', 'columns': '*'})
    request(denied_completion, broker, 403)
    finished = request(completion, broker)
    assert finished['outcome'] == 'opened' and finished['envelopeRevision'] == rotated_again
    assert finished['accessRevision'] == later_access['accessRevision']
    finish_revision = finished['completionRevision']
    confirmed = {**later_delivery, 'check': True, 'completionRevision': finish_revision}
    confirmed_state = request(confirmed, broker)
    assert confirmed_state['term'] == envelope['term'] and confirmed_state['fenceRevision'] > finish_revision
    assert confirmed_state['completionRevision'] == finish_revision and 'record' not in confirmed_state
    request({**confirmed, 'completionRevision': finish_revision - 1}, broker, 404)
    request({**completion, 'ik': 'vault-open-conflict', 'outcome': 'provider-unavailable'}, broker, 409)
    completion_audit = {'op': 'vaultAccessCompletionGet', 'tenant': 'A', 'subject': 'alice',
                        'accessKey': later_delivery['accessKey']}
    detail = request(completion_audit)
    assert detail['provider'] == 'key-broker' and detail['actor'] == 'alice' and detail['completionRevision'] == finish_revision
    assert 'record' not in detail and 'plaintext' not in detail
    request({**completion_audit, 'revision': finish_revision - 1}, expected=404)
    configuration = host_request(later_delivery, completion['ik'], broker)
    assert host_retrieve(configuration) == {'state': 'released', 'completionRevision': finish_revision}
    assert host_retrieve({**configuration, 'changeTerm': True}) == {
        'state': 'pending', 'completionRevision': finish_revision}
    foreign_identity = {**configuration['identity'], 'resource': 'other-secret'}
    assert host_retrieve({**configuration, 'identity': foreign_identity})['state'] == 'invalid-response'
    mismatched_origin = configuration['origin'].replace('127.0.0.1', 'localhost')
    assert host_retrieve({**configuration, 'origin': mismatched_origin})['state'] == 'pending'

    barrier_access = request({**access, 'ik': 'vault-access-revoke-race'})
    barrier_delivery = {**later_delivery, 'accessKey': 'vault-access-revoke-race',
                        'accessRevision': barrier_access['accessRevision']}
    configuration = host_request(barrier_delivery, 'vault-open-revoke-race', broker, waitForCheck=True)
    with subprocess.Popen([fixture, '--fixture-retrieve'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True) as host:
        try:
            host.stdin.write(json.dumps(configuration) + '\n')
            host.stdin.flush()
            assert select.select([host.stdout], [], [], 12)[0], 'Vault release barrier unavailable'
            assert host.stdout.readline() == 'WAITING FOR RELEASE CHECK\n'
            commit('secPolicy', actor='root', key='VaultRetrieval-write', value=None)
            host.stdin.write('continue\n')
            host.stdin.flush()
            output, errors = host.communicate(timeout=10)
            assert host.returncode == 0, errors
            assert json.loads(output)['state'] == 'denied'
            assert 'synthetic credential' not in output and 'synthetic credential' not in errors
        finally:
            if host.poll() is None:
                host.kill()
    commit('secPolicy', actor='root', key='VaultRetrieval-write', value={
        'effect': 'allow', 'action': 'write', 'role': 'writer', 'table': 'VaultRetrieval', 'columns': '*'})

    unavailable_access = request({**access, 'ik': 'vault-access-unavailable'})
    unavailable = {**later_delivery, 'accessKey': 'vault-access-unavailable',
                   'accessRevision': unavailable_access['accessRevision']}
    unavailable_receipt = host_retrieve(host_request(
        unavailable, 'vault-provider-unavailable', broker, unavailableProvider=True))
    assert unavailable_receipt['state'] == 'provider-unavailable'
    request({**confirmed, 'accessKey': unavailable['accessKey'], 'accessRevision': unavailable['accessRevision'],
             'completionRevision': unavailable_receipt['completionRevision']}, broker, 404)
    active = [node for node in range(3) if node != current]
    floors = []
    for node in active:
        until(lambda: call(node, 'status')['applied'] >= unavailable_receipt['completionRevision'] or None)
        floors.append(call(node, 'compact')['base'])
    floor = min(floors)
    start(current)
    until(lambda: call(current, 'status')['base'] >= floor or None)
    stop(until(leader))
    assert request(completion, broker) == finished
    assert request(completion_audit) == detail
    commit('vaultSetState', **change, state='disabled', expected=original, ik='vault-denied-1',
           expect='rejected: authorization denied')
    commit('secPolicy', actor='root', key='vault-lifecycle', value={
        'effect': 'allow', 'action': 'write', 'role': 'writer', 'table': 'VaultLifecycle', 'columns': '*'})
    disabled = commit('vaultSetState', **change, state='disabled', expected=original, ik='vault-disable-1')
    assert metadata(1)['stateRevision'] == disabled and metadata(1)['state'] == 'disabled'
    request({**access, 'expected': disabled, 'ik': 'vault-access-disabled'}, expected=409)
    request(later_delivery, broker, 404)
    request(confirmed, broker, 404)
    commit('vaultSetState', **change, state='enabled', expected=original, ik='vault-stale-1',
           expect='rejected: vault envelope conflict')
    enabled = commit('vaultSetState', **change, state='enabled', expected=disabled, ik='vault-enable-1')
    assert metadata(1)['state'] == 'enabled'
    request(later_delivery, broker, 404)
    revoked = commit('vaultSetState', **change, state='revoked', expected=enabled, ik='vault-revoke-1')
    current_version = metadata(1)
    assert current_version['state'] == 'revoked' and current_version['stateRevision'] == revoked
    request({**access, 'expected': revoked, 'ik': 'vault-access-revoked'}, expected=409)
    assert request({**audit, 'revision': with_access['accessRevision']}) == entry
    draft, wrap_chunks = stage(1, replacement(envelope1, rotated_again, 'fixture-2'), 'rewrap-revoked', rewrap=rotated_again)
    upload(draft, wrap_chunks)
    commit('vaultPublish', **draft, ik='vault-rewrap-revoked', expect='rejected: vault envelope conflict')
    assert request({**rewrap_audit, 'revision': rotated}) == audit_rotate
    commit('secPolicy', actor='root', key='VaultAudit-read', value=None)
    request(audit, expected=404)
    request({**rewrap_audit, 'revision': rotated}, expected=404)
    request({**completion_audit, 'revision': finish_revision}, expected=404)
    assert current_version['stateActor'] == 'alice' and current_version['recordingRevision'] == original
    commit('vaultSetState', **change, state='enabled', expected=revoked, ik='vault-revive-1',
           expect='rejected: vault envelope conflict')
    assert metadata(1, revision=disabled)['state'] == 'disabled'
    assert metadata(1, revision=original) == first
    for disk in directory.glob('node*.sqlite'):
        with sqlite3.connect(disk) as connection:
            snapshot = connection.execute('SELECT payload FROM native_raft_snapshot').fetchone()
            assert snapshot and snapshot[0]
            assert b'synthetic credential only used by the vault fixture' not in disk.read_bytes()
            private_rows = connection.execute("SELECT COUNT(*) FROM temporal_versions WHERE relation='@vault/parts'").fetchone()[0]
            assert private_rows >= len(chunks)
    print('PASS: vault provider handoff, scoped key rewrap, audited completion, access revocation, and snapshot recovery')
