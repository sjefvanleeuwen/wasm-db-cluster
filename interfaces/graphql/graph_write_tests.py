"""Verify generated GraphQL mutations against the same three-node HTTPS fixture."""


def verify_graphql_mutations(request, auth, schema_revision, data_revision, direct=None):
    root = f"""
    mutation {{
      ontologyGraphWrite(input:{{
        idempotencyKey:"graphql-nested-01"
        schemaRevision:"{schema_revision}"
        dataRevision:"{data_revision}"
        from:"1970-01-01T00:00:00.000Z"
        to:"1970-01-01T00:00:00.010Z"
        source:"urn:graphql:nested"
        edits:[
          {{create_order:{{ key:"po-nested", fields:{{ total:"2.10" }} }}}}
          {{connect_supplies:{{ assertion:"nested-supplies-1", subject:"s1", object:"po-nested" }}}}
          {{connect_supplies:{{ assertion:"nested-supplies-2", subject:"s1", object:"p1" }}}}
        ]
      }}) {{requestId revision committed outcome}}
    }}
    """
    created = request(root, auth=auth)
    if "errors" in created:
        diagnostic = None
        if direct is not None:
            scalar = {"$raftdb.scalar/v1": {"type": "decimal", "value": "2.10"}}
            diagnostic = direct({
                "op": "ontologyGraphWrite", "tenant": "A", "catalog": "trade", "version": "v1",
                "ik": "graphql-nested-01", "schemaRevision": int(schema_revision),
                "dataRevision": int(data_revision), "from": 0, "to": 10, "source": "urn:graphql:nested",
                "edits": [
                    ["create", "order", "po-nested", {"total": scalar}],
                    ["connect", "supplies", "nested-supplies-1", "s1", "po-nested"],
                    ["connect", "supplies", "nested-supplies-2", "s1", "p1"],
                ],
            })
        raise AssertionError({"graphql": created, "direct": diagnostic})
    result = created["data"]["ontologyGraphWrite"]
    assert result["committed"] and result["outcome"] == "applied"
    assert request(root, auth=auth) == created
    query = f'{{order(key:"po-nested",at:"1970-01-01T00:00:00.005Z",revision:"{result["revision"]}") {{ total _revision }} }}'
    assert request(query, auth=auth) == {"data": {"order": {
        "total": "2.10", "_revision": result["revision"],
    }}}
    history = f'''{{
      _history_supplier(key:"s1", revision:"{result["revision"]}",
        from:"1970-01-01T00:00:00.000Z", to:"1970-01-01T00:00:00.010Z") {{
        nodes {{ _revision supplies(first:1) {{ nodes {{ _key total }} hasNext nextCursor }} }}
      }}
    }}'''
    first_page = request(history, auth=auth)["data"]["_history_supplier"]["nodes"][0]
    first = first_page["supplies"]
    assert first_page["_revision"] == result["revision"] and first["hasNext"] and first["nextCursor"], first_page
    seen = [node["_key"] for node in first["nodes"]]
    cursor = first["nextCursor"]
    while cursor:
        continuation = history.replace("supplies(first:1)", f'supplies(first:1, after:"{cursor}")')
        page = request(continuation, auth=auth)["data"]["_history_supplier"]["nodes"][0]["supplies"]
        assert len(page["nodes"]) == 1, page
        key = page["nodes"][0]["_key"]
        assert key not in seen, (seen, page)
        seen.append(key)
        cursor = page["nextCursor"]
        assert page["hasNext"] == bool(cursor), page
    assert {"p1", "po-nested"}.issubset(seen), seen
    invalid = root.replace('"graphql-nested-01"', '"graphql-nested-invalid"').replace('total:"2.10"', "total:2.1")
    assert request(invalid, auth=auth, expected=400).get("errors")
    ambiguous = root.replace(
        '{create_order:{ key:"po-nested", fields:{ total:"2.10" } }}',
        '{create_order:{ key:"po-nested", fields:{ total:"2.10" } } '
        'create_supplier:{key:"impossible"}}',
    ).replace('"graphql-nested-01"', '"graphql-nested-ambiguous"')
    result = request(ambiguous, auth=auth)
    assert "Select one graph edit operation" in result["errors"][0]["message"], result
    print("PASS: generated GraphQL typed nested mutation, stable receipt and exact committed scalar values")
