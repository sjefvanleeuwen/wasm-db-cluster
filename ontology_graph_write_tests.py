"""Verify atomic ontology writes in Raft's real authenticated HTTPS path."""


def verify_graph_write(request, write, scope, schema_revision, data_revision, order_table, supplier_table, amount, note,
                       reviewer, api, token, leader, until, call, start, stop):
    def decimal(value):
        return {"$raftdb.scalar/v1": {"type": "decimal", "value": value}}

    def command(key, edits, *, base=data_revision, start_at=0, end_at=None, schema=schema_revision):
        body = {"op": "ontologyGraphWrite", **scope, "ik": key, "schemaRevision": schema, "dataRevision": base,
                "from": start_at, "source": "urn:order:transaction", "edits": edits}
        if end_at is not None:
            body["to"] = end_at
        return body

    def records(table, key, at=15, revision=None):
        body = {"op": "query", "at": at, "plan": {"op": "scan", "table": table, "key": key}}
        if revision is not None:
            body["revision"] = revision
        return [row["values"] for row in request(body)["rows"]]

    def edges(key, at=15, revision=None):
        body = {"op": "ontologyAssertions", **scope, "predicate": "supplied-by",
                "entity": key, "direction": "outgoing", "at": at}
        if revision is not None:
            body["revision"] = revision
        return [row["values"]["object"] for row in request(body)["rows"]]

    first = command("atomic-graph-0001", [
        ["create", "order", "g1", {"order-total": decimal("3.40"), "note": "buyer"}],
        ["create", "supplier", "s1", {}], ["connect", "supplied-by", "g-a", "g1", "s1"],
    ])
    created = request(first)
    retried = request(first)
    assert retried == created, {"created": created, "retried": retried}
    revision = created["revision"]
    assert records(order_table, "g1", revision=revision)[0] == {"tenant": "A", amount: decimal("3.40"), note: "buyer"}
    assert records(supplier_table, "s1", revision=revision) == [{"tenant": "A"}]
    assert edges("g1", revision=revision) == ["s1"]

    for key, target, actor in (("bad", "nonexistent", token("root")), ("hidden", "supplier-b", reviewer)):
        if key == "hidden":
            write("secPolicy", key="nested-writer", value={
                "effect": "allow", "action": "write", "role": "market-reviewer", "table": "*", "columns": "*",
            })
        failure = request(command(f"atomic-graph-{key}", [
            ["create", "order", key, {}], ["connect", "supplied-by", f"{key}-a", key, target],
        ], base=revision), 409, actor)
        assert failure["outcome"] == "rejected: temporal referential integrity"
        assert records(order_table, key) == [] and edges(key) == []

    missing = request(command("atomic-graph-minimum", [["create", "order", "orphan", {}]], base=revision), 409)
    assert missing["outcome"] == "rejected: ontology graph constraint"
    assert records(order_table, "orphan") == []
    excess = request(command("atomic-graph-maximum", [
        ["correct", "order", "g1", {"order-total": decimal("44.00")}],
        ["connect", "supplied-by", "excess", "g1", "supplier-a"],
    ], base=revision, start_at=10, end_at=20), 409)
    assert excess["outcome"] == "rejected: ontology graph constraint"
    assert records(order_table, "g1")[0][amount] == decimal("3.40") and edges("g1") == ["s1"]
    write("secPolicy", key="hide-existing-graph-target", value={
        "effect": "deny", "action": "read", "role": "market-reviewer", "table": "OntologyEndpointKeys",
        "columns": ["entityKey"], "where": {"field": "entityKey", "equals": "s1"},
    })
    blocked = request(command("atomic-graph-hidden-disconnect", [
        ["correct", "order", "g1", {"note": "would be rolled back"}], ["disconnect", "supplied-by", "g-a", "g1", "s1"],
    ], base=revision, start_at=10, end_at=20), 403, reviewer)
    assert blocked["outcome"] == "rejected: authorization denied"
    assert records(order_table, "g1")[0][note] == "buyer" and edges("g1") == ["s1"]

    correction = command("atomic-graph-correction", [
        ["connect", "supplied-by", "replacement", "g1", "supplier-a"],
        ["correct", "order", "g1", {"order-total": decimal("4.25")}],
        ["disconnect", "supplied-by", "g-a", "g1", "s1"],
    ], base=revision, start_at=10, end_at=20)
    corrected = request(correction)
    assert request(correction) == corrected
    assert records(order_table, "g1")[0] == {"tenant": "A", amount: decimal("4.25"), note: "buyer"}
    assert records(order_table, "g1", at=20)[0][amount] == decimal("3.40")
    assert edges("g1") == ["supplier-a"] and edges("g1", at=20) == ["s1"]
    assert edges("g1", revision=revision) == ["s1"]

    clear = request(command("atomic-graph-null", [["correct", "order", "g1", {"note": None}]],
                            base=corrected["revision"], start_at=10, end_at=20))
    assert records(order_table, "g1")[0] == {"tenant": "A", amount: decimal("4.25"), note: None}
    stale = request(command("atomic-graph-stale", [["correct", "order", "g1", {"note": "stale"}]],
                            base=revision, start_at=10, end_at=20), 409)
    assert stale["outcome"] == "rejected: stale ontology graph revision"
    stale_schema = request(command("atomic-graph-schema", [["create", "supplier", "other", {}]],
                                   base=clear["revision"], schema=schema_revision-1), 409)
    assert stale_schema["outcome"] == "rejected: stale ontology graph revision"
    edited_retry = {**correction, "source": "urn:edited:transaction"}
    assert request(edited_retry, 409)["outcome"] == "rejected: idempotency key conflict"

    elected = until(leader)
    followers = [i for i in range(3) if i != elected]
    for follower in followers:
        stop(follower)
    before = call(elected, "status")["commit"]
    minority = command("atomic-graph-minority", [["create", "supplier", "minority", {}]], base=clear["revision"])
    status, response = api(elected, minority, token("root"))
    assert status == 503 and call(elected, "status")["commit"] == before, (status, response)
    start(followers[0])
    receipt = request(minority)
    assert request(minority) == receipt and records(supplier_table, "minority") == [{"tenant": "A"}]
    start(followers[1])
    print("PASS: atomic typed entity and edge commits, staged temporal bounds, rollback, stale revisions, stable receipts and quorum")
