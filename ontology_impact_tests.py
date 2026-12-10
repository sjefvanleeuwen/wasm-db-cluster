"""Verify historical, authorized ontology what-if previews over HTTPS."""

from ontology_catalog_tests import encoded_parts
from ontology_migration_tests import verify_migration


def verify_impact(api, token, leader, until, call, start, stop):
    root = token("root")
    scope = {"tenant": "A", "catalog": "purchase"}
    serial = 0

    def request(body, actor=root, status=200):
        def once():
            elected = leader()
            if elected is None:
                return None
            actual, result = api(elected, body, actor)
            if actual == 503 and result.get("error") in (
                "Leader/quorum unavailable", "Quorum unavailable; retry with same idempotency key"
            ):
                return None
            assert actual == status, (body, actual, status, result)
            return result
        return until(once)

    def write(op, *, actor=root, status=200, **details):
        nonlocal serial
        serial += 1
        return request({"op": op, "ik": f"impact-suite-{serial:04}", **details}, actor, status)

    def stage(version, draft, definition):
        parts = encoded_parts(definition)
        write("ontologyDraft", **scope, draft=draft, version=version, source=f"urn:impact:{version}", parts=len(parts))
        for index, value in enumerate(parts):
            write("ontologyPart", tenant="A", draft=draft, index=index, hex=value)
        write("ontologyValidate", tenant="A", draft=draft)
        write("ontologyReview", tenant="A", draft=draft)

    def policy(key, role, action, effect="allow", table="*", columns="*"):
        write("secPolicy", key=key, value={"effect": effect, "table": table, "columns": columns,
              "action": action, "role": role})

    def record(table, entity, value):
        return write("secWrite", changes=[{"op": "set", "table": table, "key": entity,
                                          "from": 0, "value": {"tenant": "A", **value}}])

    for action in ("read", "history", "write"):
        policy(f"impact-admin-{action}", "security-admin", action)
    write("secIdentity", subject="impact-author", value={"tenant": "A", "roles": ["ontology-author"]})
    write("secIdentity", subject="impact-outsider", value={"tenant": "B", "roles": ["ontology-author"]})
    author, outsider = token("impact-author"), token("impact-outsider")

    v1 = {
        "classes": [{"id": "order", "name": "Order"}, {"id": "supplier", "name": "Supplier"}],
        "properties": [{"id": "total", "class": "order", "name": "Order total", "type": "decimal", "required": True}],
        "relationships": [{"id": "supplier-link", "source": "order", "target": "supplier", "name": "Supplied by", "maxTargets": 1},
                          {"id": "summary", "source": "order", "target": "supplier", "name": "Supplier summary"},
                          {"id": "backup", "source": "order", "target": "supplier", "name": "Backup supplier"},
                          {"id": "billing", "source": "order", "target": "supplier", "name": "Billing supplier"}],
        "rules": [{"id": "summarize", "kind": "subproperty", "child": "supplier-link", "parent": "summary"}],
    }
    stage("v1", "initial", v1)
    published = write("ontologyPublish", tenant="A", draft="initial")
    write("ontologySchemaDraft", **scope, draft="install-v1", version="v1", parts=0)
    preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "install-v1"})
    write("ontologySchemaApply", tenant="A", draft="install-v1", base=preview["base"])
    order, supplier = preview["classes"]["order"], preview["classes"]["supplier"]
    total = {"$raftdb.scalar/v1": {"type": "decimal", "value": "0.10"}}
    value = record(order["relation"], "order-1", {order["properties"][0]["field"]: total})
    record(supplier["relation"], "supplier-1", {})
    asserted = write("ontologyAssert", **scope, version="v1", predicate="supplier-link", subject="order-1",
                     object="supplier-1", assertion="invoice", source="urn:invoice:01", **{"from": 0})
    write("ontologyAssert", **scope, version="v1", predicate="backup", subject="order-1", object="supplier-1",
          assertion="backup-agreement", source="urn:backup:01", **{"from": 0})
    consumer = ["consumer", "client-v1", "purchasing-app"]
    reference = ["relationship", "v1", "supplier-link"]
    write("ontologyDependencyRegister", **scope, visibility="tenant", **{"from": consumer, "to": reference})
    registered = write("ontologyDependencyRegister", **scope, visibility="tenant",
                       **{"from": consumer, "to": ["property", "v1", "total"]})

    v2 = {**v1, "properties": [{**v1["properties"][0], "name": "Net total"}],
          "relationships": [{**v1["relationships"][0], "id": "domestic-supplier", "name": "Domestic supplier"},
                            {**v1["relationships"][0], "id": "external-supplier", "name": "External supplier"},
                            *v1["relationships"][1:]],
          "rules": [{"id": "assign-billing", "kind": "subproperty", "child": "backup", "parent": "billing"}]}
    stage("v2", "split", v2)
    query = {"op": "ontologyImpactPreview", "tenant": "A", "draft": "split", "revision": registered["revision"],
             "at": 8, "mapping": {"supplier-link": ["domestic-supplier", "external-supplier"]}}
    before = request(query)
    assert before == request(query) and before["complete"]
    assert before["base"] == {"version": "v1", "source": "urn:impact:v1",
                              "publicationRevision": published["publicationRevision"]}
    assert before["stableIdConflicts"] == []
    changes = {item["id"]: item for item in before["changes"]}
    assert changes["total"]["status"] == "renamed" and changes["total"]["after"]["name"] == "Net total"
    assert changes["supplier-link"]["status"] == "split"
    assert any(item["id"] == "supplier-link" and item["before"]["maxTargets"] == 1 for item in before["constraints"])
    assert {"from": "supplier-link", "candidates": ["domestic-supplier", "external-supplier"],
            "reviewRequired": True} in before["migrations"]
    facts = {fact["term"]: fact for fact in before["facts"]}
    assert facts["total"]["value"] == total and facts["total"]["recordingRevision"] == value["revision"]
    assert facts["supplier-link"]["values"]["source"] == "urn:invoice:01"
    assert facts["supplier-link"]["values"]["recordingRevision"] == asserted["revision"]
    assert any(path["nodes"] == [reference, consumer] for path in before["dependencyPaths"])
    inferred = {item["status"]: item for item in before["inferences"]}
    removed = inferred["removed"]["before"]["values"]
    assert removed["predicate"] == "summary"
    assert removed["proofs"][0]["premises"][0]["values"]["source"] == "urn:invoice:01"
    assert removed["proofs"][0]["rules"][0]["publicationRevision"] == published["publicationRevision"]
    added = inferred["added"]["after"]["values"]
    assert added["predicate"] == "billing"
    assert added["proofs"][0]["premises"][0]["values"]["source"] == "urn:backup:01"
    rule = added["proofs"][0]["rules"][0]
    assert rule["draft"] == "split" and rule["draftRevision"] == before["draft"]["revision"]
    assert "publicationRevision" not in rule
    request({**query, "mapping": {"supplier-link": ["order"]}}, status=400)
    request(query, outsider, 403)
    assert request(query, author)["facts"] == []
    assert not request({**query, "limit": 1})["complete"]

    for action in ("read", "history"):
        policy(f"impact-author-{action}", "ontology-author", action)
    policy("impact-author-hide-source", "ontology-author", "read", "deny", "OntologyAssertions", ["source"])
    visible = request(query, author)
    assert any(fact["term"] == "supplier-link" and "source" not in fact["values"] for fact in visible["facts"])
    assert len(visible["inferences"]) == 2
    for inference in visible["inferences"]:
        for side in ("before", "after"):
            if inference[side] is not None:
                assert all("source" not in premise["values"] for proof in inference[side]["values"]["proofs"]
                           for premise in proof["premises"])
    write("secPolicy", key="impact-author-history", value=None)
    hidden = request(query, author)
    assert hidden["facts"] == hidden["inferences"] == []
    request({"op": "ontologyGet", **scope, "version": "v2"}, status=404)
    write("ontologyPublish", tenant="A", draft="split")
    assert request({"op": "ontologyGet", **scope, "version": "v1"})["publicationRevision"] == published["publicationRevision"]
    assert request(query) == before
    print("PASS: pinned ontology impact preview, stable rename and split, authorized historical facts and inference proofs")
    verify_migration(request, write, token, scope, query["revision"], api, leader, until, call, start, stop)
