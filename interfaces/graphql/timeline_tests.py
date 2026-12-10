"""Exercise bounded GraphQL paths, temporal intersections and cursor trust."""

import json


def verify_timeline(request, write, insert, exact, scope, order_binding, root, reader, live, api, leader, until, test_mcp):
    for key, amount in [('p2', '2.10'), ('p3', '3.10')]:
        insert('order', key, {'total': exact('decimal', amount)})
    for key in ('p1', 'p2', 'p3'):
        write('ontologyAssert', **scope, predicate='supplies', subject='s1', object=key,
              assertion='supply-' + key, source='urn:graphql:source:' + key, **{'from': 0})

    point = '''{
      order(key:"p1") { _revision supplier_hlink { _key _revision
        page: _page_supplies(first:1) { nodes { _key _revision total } hasNext nextCursor }
      } }
    }'''

    def result(query, cursor=None, *, auth=live):
        if cursor is not None:
            query = query.replace('first:1', 'first:1, after:' + json.dumps(cursor), 1)
        return request(query, auth=auth)

    def edge_page(reply):
        return reply['data']['order']['supplier_hlink']['page']

    first = result(point)
    first_page = edge_page(first)
    revision = first['data']['order']['_revision']
    assert first['data']['order']['supplier_hlink']['_revision'] == revision
    assert first_page['nodes'] == [{'_key': 'p1', '_revision': revision, 'total': '0.10'}], first
    assert first_page['hasNext'] and first_page['nextCursor']
    cursor = first_page['nextCursor']

    # The continuation sees its pinned row values, even after a concurrent
    # correction, while each page uses the current read policy.
    insert('order', 'p2', {'total': exact('decimal', '20.10')})
    second = edge_page(result(point, cursor))
    assert second['nodes'] == [{'_key': 'p2', '_revision': revision, 'total': '2.10'}] and second['hasNext']
    assert result(point, cursor, auth=reader).get('errors')
    assert result(point.replace('key:"p1"', 'key:"p2"'), cursor).get('errors')
    changed = cursor[:-1] + ('1' if cursor[-1] != '1' else '0')
    assert result(point, changed).get('errors')
    elected = until(leader)
    denied, _ = api(elected, {'op': 'ontologyEntityRead', **scope, 'roots': [],
                             '_resume': {'revision': int(revision), 'historic': False}}, live)
    assert denied == 400

    write('secPolicy', key='graphql-hide-next-edge', value={
        'effect': 'deny', 'action': 'read', 'subject': 'live-reader', 'table': 'OntologyAssertions',
        'columns': ['object'], 'where': {'field': 'assertion', 'equals': 'supply-p2'}})
    without_edge = edge_page(result(point, cursor))
    assert [row['_key'] for row in without_edge['nodes']] == ['p3'] and not without_edge['hasNext']
    write('secPolicy', key='graphql-hide-next-edge', value=None)
    total_field = next(prop['field'] for prop in order_binding['properties'] if prop['id'] == 'total')
    write('secPolicy', key='graphql-hide-cursor-parent', value={
        'effect': 'deny', 'action': 'read', 'subject': 'live-reader', 'table': order_binding['relation'], 'columns': '*',
        'where': {'field': total_field, 'equals': exact('decimal', '0.10')}})
    hidden_parent = result(point, cursor)
    assert hidden_parent['data']['order'] is None and hidden_parent.get('errors')
    write('secPolicy', key='graphql-hide-cursor-parent', value=None)

    write('secPolicy', key='graphql-hide-next-key', value={
        'effect': 'deny', 'action': 'read', 'subject': 'live-reader', 'table': 'OntologyEndpointKeys',
        'columns': ['entityKey'], 'where': {'field': 'entityKey', 'equals': 'p3'}})
    assert edge_page(result(point, second['nextCursor'])) == {'nodes': [], 'hasNext': False, 'nextCursor': None}

    insert('order', 'p1', {'total': exact('decimal', '10.10')}, start=10, end=20)
    insert('supplier', 's1', {'label': 'Updated'}, start=12, end=16)
    latest = None
    for assertion in ('purchase-supplier', 'purchase-contract') if test_mcp else ('purchase-supplier',):
        latest = write('ontologyRetract', **scope, predicate='supplier-link', subject='p1', object='s1', assertion=assertion,
                       source='urn:graphql:withdrawn', **{'from': 17})
    history = '''{
      _history_order(key:"p1", from:"1970-01-01T00:00:00.005Z", to:"1970-01-01T00:00:00.022Z", first:1) {
        nodes { total _revision _validFrom _validTo supplier_hlink {
          nodes { label _revision _validFrom _validTo } hasNext
        } } hasNext nextCursor
      }
    }'''

    def time(ms):
        return f'1970-01-01T00:00:00.{ms:03}Z'

    def history_page(cursor=None):
        return result(history, cursor, auth=root)['data']['_history_order']

    initial = history_page()
    parent = initial['nodes'][0]
    pin = parent['_revision']
    assert parent['_validFrom'] == time(5) and parent['_validTo'] == time(10)
    assert parent['supplier_hlink'] == {'nodes': [{'label': 'Acme', '_revision': pin, '_validFrom': time(5),
                                                  '_validTo': time(10)}], 'hasNext': False}
    following = history_page(initial['nextCursor'])
    middle = following['nodes'][0]
    assert middle['_revision'] == pin and middle['total'] == '10.10' and middle['_validTo'] == time(20)
    assert middle['supplier_hlink']['nodes'] == [
        {'label': label, '_revision': pin, '_validFrom': time(start), '_validTo': time(stop)}
        for label, start, stop in [('Acme', 10, 12), ('Updated', 12, 16), ('Acme', 16, 17)]]
    final = history_page(following['nextCursor'])
    assert final['nodes'][0]['_validFrom'] == time(20) and final['nodes'][0]['_validTo'] == time(22)
    assert final['nodes'][0]['supplier_hlink'] == {'nodes': [], 'hasNext': False}
    assert not final['hasNext'] and final['nextCursor'] is None
    assert result(history)['data']['_history_order']['nodes'] == []
    print('PASS: GraphQL current-only cursor, newest policy and nested temporal interval intersections')
    return latest['revision']
