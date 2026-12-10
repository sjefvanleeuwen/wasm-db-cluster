"""Verify generated GraphQL mutations against the same three-node HTTPS fixture."""


def verify_graphql_mutations(request, auth, schema_revision, data_revision):
    root = f"""
    mutation {{
      ontologyGraphWrite(input:{{
        idempotencyKey:"graphql-nested-01"
        schemaRevision:"{schema_revision}"
        dataRevision:"{data_revision}"
        from:"1970-01-01T00:00:00.000Z"
        source:"urn:graphql:nested"
        edits:[
          {{create_order:{{ key:"po-nested", fields:{{ total:"2.10", delivery:"2026-03-04T11:00:00.123456789Z" }} }}}}
          {{connect_supplier_hlink:{{ assertion:"nested-link", subject:"po-nested", object:"s1" }}}}
        ]
      }}) {{requestId revision committed outcome}}
    }}
    """
    created = request(root, auth=auth)
    assert "errors" not in created, created
    result = created["data"]["ontologyGraphWrite"]
    assert result["committed"] and result["outcome"] == "applied"
    assert request(root, auth=auth) == created
    query = (f'{{order(key:"po-nested",revision:"{result["revision"]}",at:"1970-01-01T00:00:00.015Z")'
             '{ total delivery supplier_hlink{ _key label } } }')
    assert request(query, auth=auth) == {"data": {"order": {
        "total": "2.10", "delivery": "2026-03-04T11:00:00.123456789Z", "supplier_hlink": {"_key": "s1", "label": "Acme"},
    }}}
    invalid = root.replace('"graphql-nested-01"', '"graphql-nested-invalid"').replace('total:"2.10"', "total:2.1")
    assert request(invalid, auth=auth, expected=400).get("errors")
    ambiguous = root.replace(
        '{connect_supplier_hlink:{ assertion:"nested-link", subject:"po-nested", object:"s1" }}',
        '{connect_supplier_hlink:{ assertion:"nested-link", subject:"po-nested", object:"s1" } '
        'create_supplier:{key:"impossible"}}',
    ).replace('"graphql-nested-01"', '"graphql-nested-ambiguous"')
    result = request(ambiguous, auth=auth)
    assert "Select one graph edit operation" in result["errors"][0]["message"], result
    print("PASS: generated GraphQL typed nested mutation, stable receipt and exact committed scalar values")
