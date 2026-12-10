"""Extend the HTTPS schema fixture with durable named relationship assertions."""


def verify_assertions(request, write, token, order_relation, supplier_relation):
    scope = {"tenant": "A", "catalog": "trade", "version": "v2", "predicate": "supplier-link"}
    identity = {**scope, "subject": "order-1", "assertion": "order-invoice"}

    def related(*, actor=None, entity="order-1", direction="outgoing", status=200, **coordinates):
        body = {"op": "ontologyAssertions", **scope, "entity": entity, "direction": direction, **coordinates}
        result = request(body, status=status) if actor is None else request(body, actor, status)
        return result["rows"] if status == 200 else result

    def assert_target(target, *, actor=None, status=200, **overrides):
        payload = {**identity, "object": target, "source": "urn:invoice:prior", "from": 0, **overrides}
        return (write("ontologyAssert", status=status, **payload) if actor is None else
                write("ontologyAssert", actor=actor, status=status, **payload))

    def rule(key, effect, action, table="*", columns="*", **conditions):
        write("secPolicy", key=key, value={"effect": effect, "action": action, "role": "edge-review",
                                         "table": table, "columns": columns, **conditions})

    write("secIdentity", subject="edge-reviewer", value={"tenant": "A", "roles": ["edge-review"]})
    reviewer = token("edge-reviewer")
    outsider = token("outside")
    rule("edge-read", "allow", "read")
    rule("edge-history", "allow", "history")
    rule("edge-write", "allow", "write", "OntologyAssertions")
    write("secWrite", changes=[{"op": "set", "table": supplier_relation, "key": "supplier-2",
                                "value": {"tenant": "A", "oldName": "Alternate"}, "from": 0}])

    request({"op": "ontologyAssert", **identity, "object": "supplier-1", "source": "urn:forged",
             "ik": "edge-forged-actor", "actor": "edge-reviewer"}, status=400)
    request({"op": "secWrite", "ik": "edge-forged-storage", "changes": [
        {"op": "set", "table": "@ontology/assertions", "key": "fake", "value": {"tenant": "A"}}
    ]}, status=400)
    assert_target("order-1", status=409)
    assert_target("supplier-1", actor=outsider, status=403)
    assert related(at=15) == []

    first = assert_target("supplier-1")
    correction = {"op": "ontologyAssert", **identity, "object": "supplier-2", "source": "urn:invoice:corrected",
                  "from": 10, "to": 20, "ik": "edge-invoice-0001"}
    corrected = request(correction, reviewer)
    request(correction, reviewer)
    assert related(at=15, revision=first["revision"])[0]["values"] == {
        **identity, "object": "supplier-1", "source": "urn:invoice:prior", "recordedBy": "root",
        "recordingRevision": first["revision"], "direction": "outgoing", "asserted": True,
    }
    active = related(at=15, revision=corrected["revision"])[0]["values"]
    assert active == {**identity, "object": "supplier-2", "source": "urn:invoice:corrected",
                      "recordedBy": "edge-reviewer", "recordingRevision": corrected["revision"],
                      "direction": "outgoing", "asserted": True}
    assert [row["values"] for row in related(entity="supplier-2", direction="incoming", at=15)] == [active]
    segments = related(**{"from": 5, "to": 25})
    assert sorted((row["validFrom"], row["validTo"], row["values"]["recordingRevision"]) for row in segments) == [
        (5, 10, first["revision"]), (10, 20, corrected["revision"]), (20, 25, first["revision"]),
    ]
    assert related(at=20)[0]["values"]["object"] == "supplier-1"
    assert related(actor=outsider, at=15, status=403)

    # Distinct sources may attest to the same target. They do not consume a
    # second cardinality slot. A different target with any overlap does.
    collision = assert_target("supplier-1", assertion="second-source", status=409, **{"from": 10, "to": 20})
    assert collision["outcome"] == "rejected: temporal referential integrity"
    concurrent = assert_target("supplier-2", assertion="second-source", **{"from": 10, "to": 20})
    assert len(related(at=15, revision=concurrent["revision"])) == 2
    assert_target("supplier-2", assertion="second-source", subject="other-order", status=409)
    assert_target("supplier-1", assertion="next-version", version="v3", status=409, **{"from": 10, "to": 20})
    assert_target("supplier-2", assertion="next-version", version="v3", **{"from": 10, "to": 20})
    assert [row["values"]["assertion"] for row in related(at=15, version="v3")] == ["next-version"]
    assert len(related(at=15)) == 2

    # A generic endpoint delete cannot leave dangling valid time. The sibling
    # write in the same committed batch is rolled back with the delete.
    rejected = write("secWrite", status=409, changes=[
        {"op": "set", "table": "edgeTestAtomic", "key": "side", "from": 0, "value": {"tenant": "A"}},
        {"op": "delete", "table": order_relation, "key": "order-1", "from": 14, "to": 16},
    ])
    assert rejected["outcome"] == "rejected: temporal referential integrity"
    assert request({"op": "query", "at": 15, "plan": {"op": "scan", "table": "edgeTestAtomic"}})["rows"] == []

    rule("edge-redact", "deny", "read", "OntologyAssertions", ["source", "recordedBy", "recordingRevision"])
    visible = related(actor=reviewer, at=15, revision=corrected["revision"])[0]["values"]
    assert visible["object"] == "supplier-2" and all(x not in visible for x in ("source", "recordedBy", "recordingRevision"))
    rule("edge-hide-target", "deny", "read", "OntologyEndpointKeys", ["entityKey"],
         where={"field": "entityKey", "equals": "supplier-2"})
    assert related(actor=reviewer, at=15, revision=corrected["revision"]) == []
    assert related(actor=reviewer, entity="supplier-2", direction="incoming", at=15) == []
    write("secPolicy", key="edge-hide-target", value=None)
    rule("edge-hide-target-row", "deny", "read", supplier_relation,
         where={"field": "oldName", "equals": "Alternate"})
    assert related(actor=reviewer, at=15, revision=corrected["revision"]) == []
    write("secPolicy", key="edge-hide-target-row", value=None)
    write("secPolicy", key="edge-history", value=None)
    assert related(actor=reviewer, at=15, revision=corrected["revision"]) == []
    assert related(actor=reviewer)[0]["values"]["object"] == "supplier-1"

    retracted = write("ontologyRetract", **identity, object="supplier-2", source="urn:invoice:withdrawn",
                      **{"from": 10, "to": 20})
    assert [row["values"]["assertion"] for row in related(at=15)] == ["second-source"]
    history = next(row["values"] for row in related(at=15, includeRetracted=True) if not row["values"]["asserted"])
    assert history["source"] == "urn:invoice:withdrawn" and history["recordedBy"] == "root"
    assert history["recordingRevision"] == retracted["revision"]

    def verify_after_snapshot():
        assert related(at=15, revision=corrected["revision"])[0]["values"] == active
        assert related(at=15, revision=first["revision"])[0]["values"]["recordedBy"] == "root"
        assert [row["values"]["assertion"] for row in related(at=15)] == ["second-source"]
        assert [row["values"]["assertion"] for row in related(at=15, version="v3")] == ["next-version"]
        print("PASS: named bitemporal assertions, writer and source history, distinct-target cardinality, "
              "endpoint integrity, current policy masking and snapshot recovery")

    return verify_after_snapshot
