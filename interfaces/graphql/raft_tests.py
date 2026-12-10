"""Verify the GraphQL HTTP endpoint against a real three-voter HTTPS cluster."""

import http.client
import json
import os
from pathlib import Path
import select
import subprocess

from ontology_catalog_tests import encoded_parts
from .timeline_tests import verify_timeline


def verify_graphql(api, token, leader, until, ca, first_gateway_port, *, test_mcp=False):
    scope = {'tenant': 'A', 'catalog': 'trade', 'version': 'v1'}
    root = token('root')
    reader = token('alice')
    counter = 0

    def write(op, **fields):
        nonlocal counter
        counter += 1
        body = {'op': op, 'ik': f'graphql-{counter:04}', **fields}

        def attempt():
            node = leader()
            if node is None:
                return None
            status, result = api(node, body, root)
            if status == 503:
                return None
            assert status == 200 and result['outcome'] == 'applied', (body, status, result)
            return result

        return until(attempt)

    write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['ontology-author', 'writer']})
    write('secIdentity', subject='live-reader', value={'tenant': 'A', 'roles': ['ontology-reader', 'live-query']})
    live_reader = token('live-reader')
    write('secPolicy', key='live-query-read', value={
        'effect': 'allow', 'action': 'read', 'role': 'live-query', 'table': '*', 'columns': '*'})
    for action in ('read', 'write', 'history'):
        for role in ('security-admin', 'writer'):
            write('secPolicy', key=f'{role}-{action}', value={
                'effect': 'allow', 'action': action, 'role': role, 'table': '*', 'columns': '*'})

    model = {
        'classes': [{'id': term, 'name': label} for term, label in [
            ('order', 'Purchase Order'), ('supplier', 'Supplier'), ('visit', 'Scheduled Visit')]],
        'properties': [
            {'id': 'total', 'class': 'order', 'name': 'Total', 'type': 'decimal', 'required': True},
            {'id': 'delivery', 'class': 'order', 'name': 'Delivery', 'type': 'instant'},
            {'id': 'label', 'class': 'supplier', 'name': 'Label', 'type': 'string'},
            *[{'id': kind, 'class': 'visit', 'name': kind.capitalize(), 'type': kind}
              for kind in ('date', 'time', 'zone')],
        ],
        'relationships': [
            {'id': 'supplier-link', 'name': 'Supplier', 'source': 'order', 'target': 'supplier', 'maxTargets': 1},
            {'id': 'supplies', 'name': 'Supplies', 'source': 'supplier', 'target': 'order'},
        ],
        'rules': [{'id': 'supplies-inverse', 'kind': 'inverse', 'relationship': 'supplier-link', 'inverse': 'supplies'}],
    }
    parts = encoded_parts(model)
    write('ontologyDraft', **scope, draft='graph-v1', parts=len(parts), source='urn:graphql:trade')
    for index, chunk in enumerate(parts):
        write('ontologyPart', tenant='A', draft='graph-v1', index=index, hex=chunk)
    for op in ('ontologyValidate', 'ontologyReview', 'ontologyPublish'):
        write(op, tenant='A', draft='graph-v1')
    write('ontologySchemaDraft', **scope, draft='graph-schema', parts=0)
    node = until(leader)
    status, plan = api(node, {'op': 'ontologySchemaPreview', 'tenant': 'A', 'draft': 'graph-schema'}, root)
    assert status == 200, plan
    revision = write('ontologySchemaApply', tenant='A', draft='graph-schema', base=plan['base'])['schemaRevision']

    def insert(class_id, key, values, start=0, end=None):
        binding = plan['classes'][class_id]
        fields = {prop['id']: prop['field'] for prop in binding['properties']}
        return write('secWrite', changes=[{
            'op': 'set', 'table': binding['relation'], 'key': key, 'from': start, **({'to': end} if end is not None else {}),
            'value': {'tenant': 'A', **{fields[prop]: val for prop, val in values.items()}},
        }])

    def exact(kind, value):
        return {'$raftdb.scalar/v1': {'type': kind, 'value': value}}

    insert('supplier', 's1', {'label': 'Acme'})
    insert('visit', 'v1', {'date': exact('date', '2024-10-27'), 'time': exact('time', '02:30:00.123456789'),
                           'zone': exact('zone', 'Europe/Amsterdam')})
    insert('order', 'p1', {'total': exact('decimal', '0.10'),
                          'delivery': exact('instant', '2026-03-04T11:00:00.123456789Z')})
    edge = write('ontologyAssert', **scope, predicate='supplier-link', subject='p1', object='s1',
                 assertion='purchase-supplier', source='urn:graphql:invoice', **{'from': 0})
    preview_revision = edge['revision']
    if test_mcp:
        write('ontologyAssert', **scope, predicate='supplier-link', subject='p1', object='s1',
              assertion='purchase-contract', source='urn:graphql:contract', **{'from': 0})
        draft = {**model, 'classes': [
            {**term, 'name': 'Purchase Order Updated'} if term['id'] == 'order' else term
            for term in model['classes']]}
        parts = encoded_parts(draft)
        write('ontologyDraft', tenant='A', catalog='trade', version='v2', draft='graph-v2',
              parts=len(parts), source='urn:graphql:next')
        for index, chunk in enumerate(parts):
            part = write('ontologyPart', tenant='A', draft='graph-v2', index=index, hex=chunk)
        preview_revision = part['revision']

    script = Path(__file__).with_name('server.mjs')
    origin = f'https://127.0.0.1:{first_gateway_port + node}'
    env = {**os.environ, 'RAFTDB_HTTPS_ORIGIN': origin, 'RAFTDB_HTTPS_CA': str(ca), 'RAFTDB_GRAPHQL_PORT': '0'}
    mcp = Path(__file__).parent.parent / 'mcp' / 'raft-test.mjs'

    def verify_mcp(mode):
        if test_mcp:
            subprocess.run(['node', mcp, mode], env={
                **env, 'RAFTDB_ACCESS_TOKEN': reader,
                'RAFTDB_TEST_DRAFT_REVISION': str(preview_revision),
                'RAFTDB_TEST_SCHEMA_REVISION': str(revision),
            }, check=True, timeout=30)

    server = subprocess.Popen(['node', script], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        if not select.select([server.stdout], [], [], 8)[0]:
            code = server.poll()
            detail = server.stderr.read() if code is not None else 'still running without startup output'
            raise AssertionError(f'GraphQL server did not start (exit={code}): {detail}')
        line = server.stdout.readline()
        assert line.startswith('RaftDB GraphQL listening on '), server.stderr.read()
        port = int(line.rsplit(' ', 1)[1])

        def request(query=None, *, auth=reader, path='/v1/graphql/A/trade/v1', expected=200):
            headers = {'Authorization': 'Bearer ' + auth}
            data = None
            if query is not None:
                headers['Content-Type'] = 'application/json'
                data = json.dumps({'query': query})
            connection = http.client.HTTPConnection('127.0.0.1', port, timeout=8)
            try:
                connection.request('GET' if data is None else 'POST', path, data, headers)
                response = connection.getresponse()
                body = response.read().decode()
                assert response.status == expected, (response.status, body)
                return body if data is None else json.loads(body)
            finally:
                connection.close()

        schema_path = '/v1/graphql/A/trade/v1/schema'
        sdl = request(path=schema_path)
        assert request(path=schema_path) == sdl and 'supplier_hlink: Entity_supplier\n' in sdl
        query = ('{_catalog{version schemaRevision} order(key:"p1", at:"1970-01-01T00:00:00.010Z", '
                 f'revision:"{edge["revision"]}") {{ total delivery supplier_hlink {{label}} }}}}')
        result = request(query)
        assert result == {'data': {
            '_catalog': {'version': 'v1', 'schemaRevision': str(revision)},
            'order': {'total': '0.10', 'delivery': '2026-03-04T11:00:00.123456789Z',
                      'supplier_hlink': {'label': 'Acme'}},
        }}, result
        current = request('''{
          order(key:"p1") { _revision ...Supplier }
          supplier(key:"s1") { _revision }
        } fragment Supplier on Entity_order { supplier_hlink {label _revision} }''', auth=live_reader)
        live_order = current['data']['order']
        assert live_order['supplier_hlink']['label'] == 'Acme', current
        assert live_order['supplier_hlink']['_revision'] == current['data']['supplier']['_revision'] == live_order['_revision']
        no_history = request(query, auth=live_reader)
        assert no_history['data']['order'] is None, no_history
        verify_mcp('visible')
        if test_mcp:
            write('secPolicy', key='hide-contract-assertion', value={
                'effect': 'deny', 'action': 'read', 'subject': 'alice', 'table': 'OntologyAssertions',
                'columns': ['object'], 'where': {'field': 'assertion', 'equals': 'purchase-contract'}})
            verify_mcp('one-proof')
        write('secPolicy', key='hide-edge', value={'effect': 'deny', 'action': 'read', 'subject': 'alice',
              'table': 'OntologyAssertions', 'columns': ['object']})
        hidden = request(query)
        assert hidden['data']['order']['supplier_hlink'] is None, hidden
        verify_mcp('masked')
        schedule = '''{
          _scheduledOccurrence(classId:"visit", key:"v1", dateProperty:"date", timeProperty:"time",
            zoneProperty:"zone", fold:LATER, rules:{
              zone:"Europe/Amsterdam", version:"2024a", fromUtc:"2024-01-01T00:00:00Z",
              toUtc:"2025-01-01T00:00:00Z", initialOffsetSeconds:3600, transitions:[
                {at:"2024-03-31T01:00:00Z", offsetSeconds:7200}, {at:"2024-10-27T01:00:00Z", offsetSeconds:3600}
              ]
            }) { date time zone instant zoneRulesVersion offsetSeconds }
        }'''
        occurrence = request(schedule)
        assert occurrence == {'data': {'_scheduledOccurrence': {
            'date': '2024-10-27', 'time': '02:30:00.123456789', 'zone': 'Europe/Amsterdam',
            'instant': '2024-10-27T01:30:00.123456789Z', 'zoneRulesVersion': '2024a', 'offsetSeconds': 3600,
        }}}, occurrence
        graph_data_revision = verify_timeline(
            request, write, insert, exact, scope, plan['classes']['order'], root, reader, live_reader,
            api, leader, until, test_mcp)
        from interfaces.graphql.graph_write_tests import verify_graphql_mutations
        verify_graphql_mutations(
            request, root, revision, graph_data_revision,
            direct=lambda body: api(leader(), body, root)[1],
        )
        write('secIdentity', subject='alice', value={'tenant': 'A', 'roles': ['writer']})
        request(path=schema_path, expected=403)
        request(query, expected=403)
        verify_mcp('revoked')
        from interfaces.graphql.sdk_graph_tests import verify_sdk
        verify_sdk(write, model, scope, edge['revision'], root, port, api, token, leader, until)
        print('PASS: GraphQL publication, exact scalars, pinned schedules, historical traversal and authorization over Raft HTTPS')
        if test_mcp:
            print('PASS: MCP scoped recall, named evidence, temporal history, alternate proofs and draft impact over Raft HTTPS')
    finally:
        server.terminate()
        server.wait(timeout=5)
