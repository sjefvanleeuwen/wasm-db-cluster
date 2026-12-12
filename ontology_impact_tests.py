"""Verify historical, authorized ontology what-if previews over HTTPS."""

import copy
import json
import os
from pathlib import Path
import subprocess

from ontology_catalog_tests import encoded_parts
from ontology_interchange_tests import BASE, SH, XSD, fixture, literal, ref
from ontology_migration_tests import verify_migration


def verify_impact(api, token, leader, until, call, start, stop, *, mcp=False, ca=None, first_gateway_port=None):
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
        "rules": [{"id": "summarize", "kind": "subproperty", "child": "supplier-link", "parent": "summary"},
                  {"id": "backup-summary", "kind": "subproperty", "child": "backup", "parent": "summary"}],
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
    assert {proof["premises"][0]["values"]["assertion"] for proof in removed["proofs"]} == {
        "invoice", "backup-agreement",
    }
    assert len(removed["proofs"]) == 2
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

    # Exercise the same explanation and draft preview through the public MCP tools.
    # Exercise both tools with the author's full premise access, then with one
    # premise masked for the reader. Each proof result must retain its own source path.
    write("secIdentity", subject="impact-reader", value={"tenant": "A", "roles": ["ontology-author", "impact-reader"]})
    for action in ("read", "history"):
        policy(f"impact-reader-{action}", "impact-reader", action)
    write("secPolicy", key="impact-reader-hide-invoice", value={
        "effect": "deny", "action": "read", "role": "impact-reader", "table": "OntologyAssertions",
        "columns": "*", "where": {"field": "assertion", "equals": "invoice"},
    })
    impact_reader = token("impact-reader")
    mcp_args = {
        "scope": {"tenant": "A", "catalog": "purchase", "version": "v1"},
        "inference": {"tenant": "A", "catalog": "purchase", "version": "v1", "predicate": "summary",
                       "entity": "order-1", "direction": "outgoing", "at": 8, "revision": registered["revision"]},
        "impact": {"tenant": "A", "draft": "split", "revision": registered["revision"], "at": 8,
                   "mapping": {"supplier-link": ["domestic-supplier", "external-supplier"]}},
    }
    direct = request({"op": "ontologyInferences", **mcp_args["inference"], "revision": registered["revision"]}, impact_reader)
    direct_row = next(row for row in direct["rows"] if row["values"]["object"] == "supplier-1")
    assert [proof["premises"][0]["values"]["assertion"] for proof in direct_row["values"]["proofs"]] == ["backup-agreement"]
    preview_reader = request({"op": "ontologyImpactPreview", **mcp_args["impact"]}, impact_reader)
    reader_removed = next(item for item in preview_reader["inferences"] if item["status"] == "removed")["before"]["values"]
    assert [proof["premises"][0]["values"]["assertion"] for proof in reader_removed["proofs"]] == ["backup-agreement"]
    if mcp:
        node = leader()
        assert node is not None and ca is not None and first_gateway_port is not None
        script = Path(__file__).parent / "interfaces/mcp/ontology-impact-test.mjs"

        def verify_mcp_tools(access_token, expected_proofs):
            env = {**os.environ, "RAFTDB_HTTPS_ORIGIN": f"https://127.0.0.1:{first_gateway_port + node}",
                   "RAFTDB_HTTPS_CA": str(ca), "RAFTDB_ACCESS_TOKEN": access_token,
                   "RAFTDB_TEST_ONTOLOGY_TOOLS": json.dumps({
                       **mcp_args, "expectedProofPremises": expected_proofs,
                   })}
            subprocess.run(["node", script], env=env, check=True, timeout=30)

        verify_mcp_tools(author, [["backup-agreement"], ["invoice"]])
        verify_mcp_tools(impact_reader, [["backup-agreement"]])
        print("PASS: MCP inference explanation and ontology impact preview preserve all authorized proofs and filter each proof by current access")
    write("secPolicy", key="impact-author-history", value=None)
    hidden = request(query, author)
    assert hidden["facts"] == hidden["inferences"] == []
    request({"op": "ontologyGet", **scope, "version": "v2"}, status=404)
    write("ontologyPublish", tenant="A", draft="split")
    assert request({"op": "ontologyGet", **scope, "version": "v1"})["publicationRevision"] == published["publicationRevision"]
    assert request(query) == before
    print("PASS: pinned ontology impact preview, stable rename and split, authorized historical facts and inference proofs")
    verify_migration(request, write, token, scope, query["revision"], api, leader, until, call, start, stop)
    verify_shape_impact(request, write, policy, token)


def verify_shape_impact(request, write, policy, token):
    scope = {"tenant": "A", "catalog": "shape-impact"}
    version = {**scope, "version": "v1"}

    def stage(id_, version_id, document):
        pieces = encoded_parts(document)
        write("ontologyDraft", **scope, draft=id_, version=version_id,
              source=f"urn:impact:{id_}", format="jsonld-expanded-v1", parts=len(pieces))
        for index, value in enumerate(pieces):
            write("ontologyPart", tenant="A", draft=id_, index=index, hex=value)
        return request({"op": "ontologyInterchangePreview", "tenant": "A", "draft": id_})

    def additional_shape(name, label):
        return [
            {"@id": BASE + name, "@type": [SH + "NodeShape"], SH + "targetClass": [ref(BASE + "order")],
             SH + "property": [ref(label)]},
            {"@id": label, SH + "path": [ref(BASE + "supplied-by")],
             SH + "minCount": [literal("1", XSD + "integer")]},
        ]

    before_model = fixture()
    before_model[1]["@graph"].extend(additional_shape("earlier-shape", "_:earlier-path"))
    old = stage("shape-impact-v1", "v1", before_model)
    for op in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
        published = write(op, tenant="A", draft="shape-impact-v1")
    adoption = {"tenant": "A", "draft": "shape-impact-schema"}
    write("ontologySchemaDraft", **{**version, **adoption}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **adoption})
    write("ontologySchemaApply", **adoption, base=plan["base"])
    write("secWrite", changes=[
        {"op": "set", "table": plan["classes"][class_id]["relation"], "key": key, "from": 10,
         "value": {"tenant": "A"}} for class_id, key in (("order", "shape-order"), ("supplier", "shape-supplier"))
    ])
    assertion = write("ontologyAssert", **version, predicate="supplied-by", subject="shape-order",
                      object="shape-supplier", assertion="shape-evidence", source="urn:impact:shape-evidence",
                      **{"from": 10, "to": 20})
    relation = ["relationship", "v1", "supplied-by"]
    consumer = ["consumer", "shape-client", "purchase-approval"]
    registered = write("ontologyDependencyRegister", **scope, visibility="tenant",
                       **{"from": consumer, "to": relation})
    after_model = copy.deepcopy(before_model)
    after_shapes = after_model[1]["@graph"]
    after_shapes[1][SH + "maxCount"] = [literal("2", XSD + "integer")]
    after_shapes[2:] = additional_shape("later-shape", "_:later-path")
    proposed = stage("shape-impact-v2", "v2", after_model)
    same = {"op": "ontologyImpactPreview", "tenant": "A", "draft": "shape-impact-v2",
            "revision": registered["revision"], "at": 15}
    impact = request(same)
    assert impact == request(same)
    assert impact["base"]["publicationRevision"] == published["publicationRevision"]
    assert impact["complete"] and impact["changes"] == impact["inferences"] == impact["migrations"] == []
    before = {item["shapeIri"]: item for item in old["shapes"]}
    after = {item["shapeIri"]: item for item in proposed["shapes"]}
    changes = {item["status"]: item for item in impact["constraints"]}
    for status, old_shape, new_shape in [
        ("added", None, after[BASE + "later-shape"]),
        ("removed", before[BASE + "earlier-shape"], None),
        ("modified", before[BASE + "order-shape"], after[BASE + "order-shape"]),
    ]:
        identity = (old_shape or new_shape)["id"]
        assert changes[status] == {"id": identity, "kind": "shacl", "status": status,
                                   "before": old_shape, "after": new_shape}
    assert changes["modified"]["before"]["id"] == changes["modified"]["after"]["id"]
    assert len(impact["constraints"]) == 3
    sources = [fact["values"] for fact in impact["facts"] if fact["term"] == "supplied-by"]
    assert len(sources) == 1 and sources[0]["source"] == "urn:impact:shape-evidence"
    assert sources[0]["recordingRevision"] == assertion["revision"]
    assert any(fact.get("entityKey") == "shape-order" and fact["term"] == "order" for fact in impact["facts"])
    assert any(path["nodes"] == [relation, consumer] for path in impact["dependencyPaths"])
    at_end = request({**same, "at": 20})
    assert at_end["constraints"] == impact["constraints"]
    assert all(fact["term"] != "supplied-by" for fact in at_end["facts"])
    limited = request({**same, "limit": 1})
    assert not limited["complete"] and limited["constraints"] == impact["constraints"]

    write("secIdentity", subject="shape-author", value={"tenant": "A", "roles": ["ontology-publisher", "shape-author"]})
    actor = token("shape-author")
    without_history = request(same, actor)
    assert without_history["facts"] == [] and without_history["constraints"] == impact["constraints"]
    policy("shape-author-read", "shape-author", "read")
    policy("shape-author-history", "shape-author", "history")
    policy("shape-hide-source", "shape-author", "read", "deny", "OntologyAssertions", ["source"])
    masked = request(same, actor)
    premise, = [fact["values"] for fact in masked["facts"] if fact["term"] == "supplied-by"]
    assert "source" not in premise and premise["recordingRevision"] == assertion["revision"]
    policy("shape-hide-endpoints", "shape-author", "read", "deny", "OntologyEndpointKeys", ["entityKey"])
    redacted = request(same, actor)
    assert redacted["constraints"] == impact["constraints"]
    assert not any(fact["term"] == "supplied-by" or "entityKey" in fact for fact in redacted["facts"])
    request({"op": "ontologyGet", **scope, "version": "v2"}, status=404)
    stable = request({"op": "ontologyGet", **version})
    assert stable["publicationRevision"] == published["publicationRevision"]
    print("PASS: shape-only draft impact with stable additions/removals/edits, pinned scoped evidence, "
          "dependency paths, current redaction and read-only previews")
