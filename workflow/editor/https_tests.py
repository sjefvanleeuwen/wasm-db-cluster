"""Exercise the editor's same-origin adapter against a live native HTTPS cluster."""

import http.client
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import time
import urllib.error
import urllib.request


def free_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def verify_gateway(native_port, ca_file, token, ontology_scope, workflow_scope, expected_definition, denied_token,
                   validation_draft=None):
    root = Path(__file__).resolve().parents[2]
    server_entry = root / 'interfaces' / 'workflow-editor' / 'server.mjs'
    node = shutil.which('node')
    assert node, 'Node 20+ is required for the editor gateway integration test'
    port = free_port()
    origin = f'http://127.0.0.1:{port}'
    environment = os.environ.copy()
    environment.update({
        'RAFTDB_HTTPS_ORIGIN': f'https://127.0.0.1:{native_port}',
        'RAFTDB_HTTPS_CA': str(ca_file),
        'RAFTDB_WORKFLOW_EDITOR_PORT': str(port),
        'RAFTDB_WORKFLOW_EDITOR_ORIGIN': origin,
    })
    process = subprocess.Popen([node, str(server_entry)], cwd=root, env=environment,
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    try:
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise AssertionError(f'Workflow editor server exited: {process.stderr.read()}')
            try:
                with urllib.request.urlopen(origin + '/editor.html', timeout=1) as response:
                    html = response.read().decode()
                    assert response.status == 200 and 'workflow-bindings.js' in html
                    assert "connect-src 'self'" in response.headers['Content-Security-Policy']
                break
            except (OSError, urllib.error.URLError):
                time.sleep(.05)
        else:
            raise AssertionError('Workflow editor server did not start')

        def request(body, bearer):
            conn = http.client.HTTPConnection('127.0.0.1', port, timeout=10)
            try:
                conn.request('POST', '/v1/execute', json.dumps(body), {
                    'Origin': origin, 'Authorization': 'Bearer ' + bearer, 'Content-Type': 'application/json'})
                response = conn.getresponse()
                return response.status, json.loads(response.read())
            finally:
                conn.close()

        status, ontology = request({'op': 'ontologyGet', **{key: ontology_scope[key]
            for key in ('tenant', 'catalog', 'version')}}, token)
        assert status == 200 and ontology['publicationRevision'] > 0, (status, ontology)
        if expected_definition is not None:
            status, operations = request({'op': 'workflowOperations',
                                          'tenant': ontology_scope['tenant'],
                                          'catalog': ontology_scope['catalog'],
                                          'ontologyVersion': ontology_scope['version']}, token)
            assert status == 200 and operations['operations'], (status, operations)
            assert operations['revision'] == operations['checkpointRevision']
            assert all('publisher' not in row for row in operations['operations'])
            if validation_draft is not None:
                status, validation = request({'op': 'workflowDraftValidate', 'tenant': ontology_scope['tenant'],
                                              'draft': validation_draft}, token)
                assert status == 200, (status, validation)
                assert validation['revision'] == validation['checkpointRevision']
                codes = {item['code'] for item in validation['diagnostics']}
                if 'bpmn-validation-unavailable' in codes:
                    assert not validation['ready'], validation
                else:
                    assert validation['ready'] and not codes, validation
                status, _ = request({'op': 'workflowDraftValidate', 'tenant': ontology_scope['tenant'],
                                     'draft': validation_draft}, denied_token)
                assert status == 403, status
    
            status, published = request({'op': 'workflowDefinition', **workflow_scope}, token)
            assert status == 200 and published['bindings'] == expected_definition['bindings'], (status, published)
            status, _ = request({'op': 'workflowDefinition', **workflow_scope}, denied_token)
            assert status == 403, status
        else:
            status, _ = request({'op': 'ontologyGet', **{key: ontology_scope[key]
                for key in ('tenant', 'catalog', 'version')}}, denied_token)
            assert status == 403, status
        status, _ = request({'op': 'not-an-editor-operation'}, token)
        assert status == 403, status
        print('PASS: editor same-origin adapter forwards authorized RaftDB HTTPS reads and rejects unauthorized access')
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)
