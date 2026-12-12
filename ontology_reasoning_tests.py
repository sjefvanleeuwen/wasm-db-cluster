"""Verify rule witnesses through the secured, revision-pinned HTTPS interface."""

from ontology_catalog_tests import encoded_parts


def verify_reasoning(request, token, temporal_record):
    root = token("root")
    counter = 0
    scope = {"tenant": "A", "catalog": "reasoning", "version": "v1"}

    def write(op, status=200, **fields):
        nonlocal counter
        counter += 1
        return request({"op": op, "ik": f"reasoning-suite-{counter:04}", **fields}, root, status)

    def draft(name, model, expected=200):
        chunks = encoded_parts(model)
        write("ontologyDraft", **{**scope, "version": name}, draft=name, parts=len(chunks), source="urn:model:people")
        for index, value in enumerate(chunks):
            write("ontologyPart", tenant="A", draft=name, index=index, hex=value)
        return write("ontologyValidate", expected, tenant="A", draft=name)

    def read(predicate, subject, at=15, *, actor=root, revision=None, direction="outgoing", ontology_scope=scope):
        body = {"op": "ontologyInferences", **ontology_scope, "predicate": predicate, "entity": subject,
                "direction": direction, "at": at}
        if revision is not None:
            body["revision"] = revision
        return request(body, actor, 200)["rows"]

    def derive(predicate, subject, obj, **kwargs):
        return next((row for row in read(predicate, subject, **kwargs) if row["values"]["object"] == obj), None)

    def add(name, subject, obj, start, end, predicate="reports", op="ontologyAssert", ontology_scope=scope):
        return write(op, **ontology_scope, assertion=name, subject=subject, object=obj, predicate=predicate,
                     source=f"urn:evidence:{name}", **{"from": start, "to": end})

    model = {
        "classes": [{"id": "person", "name": "Person"}], "properties": [],
        "relationships": [{"id": name, "name": name, "source": "person", "target": "person"}
                          for name in ("reports", "manages", "peer", "reachable", "can-approve")],
        "rules": [
            {"id": "manages-inverse", "kind": "inverse", "relationship": "reports", "inverse": "manages"},
            {"id": "symmetry", "kind": "symmetric", "relationship": "peer"},
            {"id": "chain", "kind": "transitive", "relationship": "reports"},
            {"id": "promotion", "kind": "subproperty", "child": "reports", "parent": "reachable"},
            {"id": "delegation", "kind": "compose", "left": "reports", "right": "peer", "result": "can-approve"},
        ],
    }
    unsupported = {**model, "relationships": [{**term, "minTargets": 1, "maxTargets": 1}
                                               for term in model["relationships"]]}
    invalid = draft("min-cardinality", unsupported, 409)
    assert invalid["outcome"] == "rejected: minimum relationship cardinality unsupported"
    invalid_composition = {**model,
                           "classes": [*model["classes"], {"id": "team", "name": "Team"}],
                           "relationships": [{**term, "target": "team"} if term["id"] == "can-approve" else term
                                             for term in model["relationships"]]}
    assert draft("invalid-composition", invalid_composition, 409)["outcome"] == "rejected: invalid ontology definition"
    draft("v1", model)
    write("ontologyReview", tenant="A", draft="v1")
    published = write("ontologyPublish", tenant="A", draft="v1")
    schema = {"tenant": "A", "draft": "reasoning-schema"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    preview = request({"op": "ontologySchemaPreview", **schema}, root, 200)
    write("ontologySchemaApply", **schema, base=preview["base"])
    relation = preview["classes"]["person"]["relation"]

    write("secIdentity", subject="proof-reader", value={"tenant": "A", "roles": ["proof-reader"]})
    reader = token("proof-reader")
    for action, roles in (("read", ["security-admin", "proof-reader"]), ("history", ["security-admin", "proof-reader"]),
                          ("write", ["security-admin"])):
        for role in roles:
            write("secPolicy", key=f"reasoning-{role}-{action}", value={"effect": "allow", "action": action,
                  "role": role, "table": "*", "columns": "*"})
    # Split the setup to stay under the replicated command size limit.
    for group in ("ABC", "DE"):
        write("secWrite", changes=[{"op": "set", "table": relation, "key": node, "from": 0,
                                    "value": {"tenant": "A"}} for node in group])
    explicit = {
        "A-B": ("A", "B", 0, 20, "reports"),
        "B-C": ("B", "C", 10, 30, "reports"),
        "A-D": ("A", "D", 3, 20, "reports"),
        "D-C": ("D", "C", 10, 25, "reports"),
        "B-A-cycle": ("B", "A", 7, 9, "reports"),
        "C-E-peer": ("C", "E", 12, 30, "peer"),
    }
    for name, args in explicit.items():
        pinned = add(name, *args)["revision"]

    # A new immutable catalog version may change inference rules without
    # rewriting the earlier version's facts, proofs, or effective history.
    scope_v2 = {**scope, "version": "v2"}
    model_v2 = {**model, "rules": [rule for rule in model["rules"] if rule["id"] != "symmetry"]}
    v2_chunks = encoded_parts(model_v2)
    write("ontologyDraft", **scope_v2, draft="v2", parts=len(v2_chunks), source="urn:model:people-v2")
    for index, value in enumerate(v2_chunks):
        write("ontologyPart", tenant="A", draft="v2", index=index, hex=value)
    write("ontologyValidate", tenant="A", draft="v2")
    write("ontologyReview", tenant="A", draft="v2")
    published_v2 = write("ontologyPublish", tenant="A", draft="v2")
    assert published_v2["publicationRevision"] > published["publicationRevision"]

    schema_v2 = {"tenant": "A", "draft": "reasoning-schema-v2"}
    write("ontologySchemaDraft", **{**scope_v2, **schema_v2}, parts=0)
    preview_v2 = request({"op": "ontologySchemaPreview", **schema_v2}, root, 200)
    write("ontologySchemaApply", **schema_v2, base=preview_v2["base"])
    relation_v2 = preview_v2["classes"]["person"]["relation"]
    write("secWrite", changes=[{"op": "set", "table": relation_v2, "key": node, "from": 0,
                                "value": {"tenant": "A"}} for node in "ABCE"])
    add("v2-A-B", "A", "B", 0, 20, predicate="reports", ontology_scope=scope_v2)
    pinned_v2 = add("v2-C-E", "C", "E", 12, 30, predicate="peer", ontology_scope=scope_v2)["revision"]

    # A new v1 fact after publishing v2 must still refresh v1's index with v1 rules.
    pinned_v1_peer = add("v1-after-v2", "A", "D", 12, 25, predicate="peer")["revision"]
    explicit["v1-after-v2"] = ("A", "D", 12, 25, "peer")
    late_assertion_revisions = {"v1-after-v2": pinned_v1_peer}
    v1_late_symmetric = derive("peer", "D", "A", at=15, revision=pinned_v1_peer)
    assert v1_late_symmetric and any(
        rule["id"] == "symmetry" and rule["publicationRevision"] == published["publicationRevision"]
        for rule in v1_late_symmetric["values"]["proofs"][0]["rules"]
    )
    key_v1_peer = "A:reasoning:v1:peer"
    stored_v1_peer = temporal_record("@ontology/derived", key_v1_peer, pinned_v1_peer)
    assert stored_v1_peer["publicationRevision"] == published["publicationRevision"]
    assert any(fact["subject"] == "D" and fact["object"] == "A" and
               fact["from"] == 12 and fact["to"] == 25 for fact in stored_v1_peer["facts"])

    # v1 still applies its published symmetry rule at the new data revision;
    # v2 does not. Both versions retain their own rule provenance.
    v1_symmetric = derive("peer", "E", "C", at=15)
    assert v1_symmetric and any(
        rule["id"] == "symmetry" and rule["publicationRevision"] == published["publicationRevision"]
        for rule in v1_symmetric["values"]["proofs"][0]["rules"]
    )
    assert derive("peer", "E", "C", at=15, ontology_scope=scope_v2) is None
    v1_inverse = derive("manages", "B", "A", at=15)
    v2_inverse = derive("manages", "B", "A", at=15, ontology_scope=scope_v2)
    assert v1_inverse and v2_inverse
    assert any(rule["publicationRevision"] == published["publicationRevision"]
               for rule in v1_inverse["values"]["proofs"][0]["rules"])
    assert any(rule["publicationRevision"] == published_v2["publicationRevision"]
               for rule in v2_inverse["values"]["proofs"][0]["rules"])
    key_v2 = "A:reasoning:v2:manages"
    assert temporal_record("@ontology/derived-state", "A:reasoning:v2", pinned_v2)["complete"]
    stored_v2 = temporal_record("@ontology/derived", key_v2, pinned_v2)
    assert stored_v2["publicationRevision"] == published_v2["publicationRevision"]
    assert any(fact["subject"] == "B" and fact["object"] == "A" for fact in stored_v2["facts"])

    def compare_full(at, predicates, revision=None, removed=()):
        direct = {(subject, predicate, obj) for name, (subject, obj, start, end, predicate) in explicit.items()
                  if name not in removed and start <= at < end
                  and (name not in late_assertion_revisions or revision is None or
                       revision >= late_assertion_revisions[name])}
        closure = set(direct)
        while True:
            reports = [(a, b) for a, predicate, b in closure if predicate == "reports"]
            peers = [(a, b) for a, predicate, b in closure if predicate == "peer"]
            extra = {(b, "peer", a) for a, b in peers}
            extra.update((b, "manages", a) for a, b in reports)
            extra.update((a, "reachable", b) for a, b in reports)
            extra.update((a, "reports", c) for a, b in reports for middle, c in reports if middle == b)
            extra.update((a, "can-approve", c) for a, b in reports for middle, c in peers if middle == b)
            if extra <= closure:
                break
            closure.update(extra)
        for predicate in predicates:
            actual = {obj for a, rel, obj in direct if a == "A" and rel == predicate}
            actual.update(row["values"]["object"] for row in read(predicate, "A", at, revision=revision))
            assert actual == {obj for a, rel, obj in closure if a == "A" and rel == predicate}

    compare_full(8, ("reports", "reachable"), pinned)
    compare_full(15, ("can-approve", "reachable"), pinned)

    assert derive("reports", "A", "A", at=8)
    assert derive("reports", "A", "A", at=9) is None
    assert derive("manages", "C", "A")
    assert derive("peer", "E", "C")
    assert derive("can-approve", "A", "E", at=11) is None
    delegated = derive("can-approve", "A", "E", at=12)["values"]["proofs"][0]
    assert {rule["id"] for rule in delegated["rules"]} == {"chain", "delegation"}
    assert all(rule["publicationRevision"] == published["publicationRevision"] for rule in delegated["rules"])
    assert [step["rule"] for step in delegated["steps"]] == ["chain", "delegation"]
    assert [(item["predicate"], item["object"]) for item in delegated["steps"][-1]["inputs"]] == [
        ("reports", "C"), ("peer", "E"),
    ]
    assert derive("reachable", "A", "C", at=20) is None
    candidates = derive("reachable", "A", "C", actor=reader, revision=pinned)["values"]["proofs"]
    assert {frozenset(p["values"]["assertion"] for p in witness["premises"]) for witness in candidates} == {
        frozenset(("A-B", "B-C")), frozenset(("A-D", "D-C")),
    }
    key = "A:reasoning:v1:reachable"
    assert temporal_record("@ontology/derived-state", "A:reasoning:v1", pinned)["complete"]
    stored = temporal_record("@ontology/derived", key, pinned)
    assert stored["publicationRevision"] == published["publicationRevision"]
    durable = [fact for fact in stored["facts"] if fact["subject"] == "A" and fact["object"] == "C"]
    assert {frozenset(p["assertion"] for p in witness["premises"]) for witness in durable} == {
        frozenset(("A-B", "B-C")), frozenset(("A-D", "D-C")),
    }
    assert all(fact["from"] == 10 and fact["to"] == 20 for fact in durable)
    historical = request({"op": "ontologyInferences", **scope, "predicate": "reachable", "entity": "A",
                          "direction": "outgoing", "revision": pinned, "from": 5, "to": 25}, reader, 200)
    edge = next(row for row in historical["rows"] if row["values"]["object"] == "C")
    assert (edge["validFrom"], edge["validTo"]) == (10, 20)
    assert len(edge["values"]["proofs"]) == 2

    for number, (table, field, target) in enumerate((
        ("OntologyAssertions", "assertion", "B-C"), ("OntologyEndpointKeys", "entityKey", "D"),
    )):
        write("secPolicy", key=f"proof-deny-{number}", value={
            "effect": "deny", "action": "read", "role": "proof-reader", "table": table,
            "columns": "*", "where": {"field": field, "equals": target},
        })
        result = derive("reachable", "A", "C", actor=reader, revision=pinned)
        if number == 0:
            assert {row["values"]["assertion"] for row in result["values"]["proofs"][0]["premises"]} == {"A-D", "D-C"}
            assert len(result["values"]["proofs"]) == 1
        else:
            assert result is None

    add("A-B", "A", "B", 0, 20, op="ontologyRetract")
    assert len(derive("reachable", "A", "C")["values"]["proofs"]) == 1
    compare_full(15, ("can-approve", "reachable"), removed=("A-B",))
    withdrawn = add("A-D", "A", "D", 3, 20, op="ontologyRetract")["revision"]
    assert derive("reachable", "A", "C") is None
    assert len(derive("reachable", "A", "C", revision=pinned)["values"]["proofs"]) == 2
    compare_full(15, ("can-approve", "reachable"), removed=("A-B", "A-D"))
    def verify_after_snapshot():
        assert temporal_record("@ontology/derived", key, pinned) == stored
        assert temporal_record("@ontology/derived", key_v2, pinned_v2) == stored_v2
        assert temporal_record("@ontology/derived", key_v1_peer, pinned_v1_peer) == stored_v1_peer
        post_compaction_peer = derive("peer", "D", "A", at=15, revision=pinned_v1_peer)
        assert post_compaction_peer and any(
            rule["id"] == "symmetry" and rule["publicationRevision"] == published["publicationRevision"]
            for rule in post_compaction_peer["values"]["proofs"][0]["rules"]
        )
        latest = temporal_record("@ontology/derived", key, withdrawn)
        assert all(fact["subject"] != "A" or fact["object"] != "C" for fact in latest["facts"])
        assert derive("reachable", "A", "C") is None
        assert len(derive("reachable", "A", "C", revision=pinned)["values"]["proofs"]) == 2
        assert derive("peer", "E", "C", at=15, ontology_scope=scope_v2) is None
        assert any(rule["publicationRevision"] == published_v2["publicationRevision"]
                   for rule in derive("manages", "B", "A", at=15,
                                      ontology_scope=scope_v2)["values"]["proofs"][0]["rules"])
        print("PASS: typed temporal inverse, symmetry, transitive and composition rules, independent visible proofs, "
              "rule-version isolation, incremental index and full recomputation, retractions, snapshots, and explicit "
              "minimum cardinality rejection")

    return verify_after_snapshot
