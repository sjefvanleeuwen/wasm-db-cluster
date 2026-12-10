"""Extend the HTTPS schema fixture with durable named relationship assertions."""

import copy
import json


VOCAB = "urn:raftdb:vocab:"
XSD = "http://www.w3.org/2001/XMLSchema#"
RDF_TYPE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"


def exported_slices(result, revision):
    assert result["profile"] == "raftdb-assertion-rows-v1" and result["revision"] == revision
    named, = result["document"]
    assert named["@id"] == "urn:raftdb:assertions:A:trade:v2"
    nodes = {node["@id"]: node for node in named["@graph"]}
    export = nodes["_:export"]
    assert export["@type"] == [VOCAB + "AssertionExport"]
    assert export[VOCAB + "revision"] == [{"@type": XSD + "integer", "@value": str(revision)}]
    return [nodes[ref["@id"]] for ref in export.get(VOCAB + "slice", [])]


def expected_quads(document):
    def resource(identifier):
        return identifier if identifier.startswith("_:") else f"<{identifier}>"

    lines = set()
    for graph in document:
        for node in graph["@graph"]:
            for predicate, terms in node.items():
                if predicate == "@id":
                    continue
                for term in terms:
                    if predicate == "@type":
                        edge, value = RDF_TYPE, resource(term)
                    else:
                        edge = predicate
                        if "@id" in term:
                            value = resource(term["@id"])
                        else:
                            value = json.dumps(term["@value"], ensure_ascii=False)
                            if "@type" in term:
                                value += "^^" + resource(term["@type"])
                    lines.add(f'{resource(node["@id"])} <{edge}> {value} {resource(graph["@id"])} .')
    return lines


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

    def export(*, actor=reviewer, syntax="jsonld-expanded-v1", status=200, **coordinates):
        return request({"op": "ontologyAssertions", **scope, "entity": "order-1", "direction": "outgoing",
                        "format": syntax, **coordinates}, actor, status)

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

    assert exported_slices(export(at=15, revision=corrected["revision"]), corrected["revision"]) == []
    rule("edge-export", "allow", "export")
    assert export(actor=outsider, at=15, revision=corrected["revision"], status=403)
    assert export(syntax="unsupported", at=15, revision=corrected["revision"], status=400)
    old, = exported_slices(export(at=15, revision=first["revision"]), first["revision"])
    assert old[VOCAB + "object"] == [{"@value": "supplier-1"}]
    assert old[VOCAB + "recordedBy"] == [{"@value": "root"}]
    assert old[VOCAB + "source"] == [{"@value": "urn:invoice:prior"}]
    open_end, = exported_slices(export(revision=first["revision"], **{"from": 5, "to": None}), first["revision"])
    assert open_end[VOCAB + "validFromMillis"] == [{"@type": XSD + "integer", "@value": "5"}]
    assert VOCAB + "validToMillis" not in open_end
    coordinates = {"from": 5, "to": 25, "revision": corrected["revision"]}
    rdf = export(**coordinates)
    slices = exported_slices(rdf, corrected["revision"])
    portable = [(row[VOCAB + "validFromMillis"][0], row[VOCAB + "validToMillis"][0],
                 row[VOCAB + "recordingRevision"][0]) for row in slices]
    assert portable == [tuple({"@value": str(value), "@type": XSD + "integer"} for value in (start, end, recorded))
                        for start, end, recorded in [(5, 10, first["revision"]), (10, 20, corrected["revision"]),
                                                     (20, 25, first["revision"])]]
    assert slices[1][VOCAB + "assertion"] == [{"@value": "order-invoice"}]
    assert slices[1][VOCAB + "asserted"] == [{"@value": "true", "@type": XSD + "boolean"}]
    assert slices[1][VOCAB + "recordedBy"] == [{"@value": "edge-reviewer"}]
    assert slices[1][VOCAB + "source"] == [{"@value": "urn:invoice:corrected"}]
    assert export(**coordinates) == rdf
    assert set(export(syntax="nquads-v1", **coordinates)["document"].splitlines()) == expected_quads(rdf["document"])
    inbound, = exported_slices(export(at=15, revision=corrected["revision"], entity="supplier-2", direction="incoming"),
                               corrected["revision"])
    assert inbound[VOCAB + "subject"] == [{"@value": "order-1"}]

    recorded = {"at": 15, "revision": corrected["revision"]}
    rule("edge-export-mask", "deny", "export", "OntologyAssertions", ["source", "recordedBy", "recordingRevision"])
    only, = exported_slices(export(**recorded), corrected["revision"])
    assert only[VOCAB + "object"] == [{"@value": "supplier-2"}]
    assert all(VOCAB + field not in only for field in ("source", "recordedBy", "recordingRevision"))
    assert related(actor=reviewer, **recorded)[0]["values"]["recordedBy"] == "edge-reviewer"
    write("secPolicy", key="edge-export-mask", value=None)
    rule("edge-export-key", "deny", "export", "OntologyEndpointKeys", ["entityKey"],
         where={"field": "entityKey", "equals": "supplier-2"})
    assert exported_slices(export(**recorded), corrected["revision"]) == []
    write("secPolicy", key="edge-export-key", value=None)
    rule("edge-export-row", "deny", "export", supplier_relation,
         where={"field": "oldName", "equals": "Alternate"})
    assert exported_slices(export(**recorded), corrected["revision"]) == []
    assert related(actor=reviewer, **recorded)[0]["values"]["object"] == "supplier-2"
    write("secPolicy", key="edge-export-row", value=None)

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
    only, = exported_slices(export(**recorded), corrected["revision"])
    assert all(VOCAB + field not in only for field in ("source", "recordedBy", "recordingRevision"))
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
    assert exported_slices(export(**recorded), corrected["revision"]) == []
    assert related(actor=reviewer)[0]["values"]["object"] == "supplier-1"

    retracted = write("ontologyRetract", **identity, object="supplier-2", source="urn:invoice:withdrawn",
                      **{"from": 10, "to": 20})
    assert [row["values"]["assertion"] for row in related(at=15)] == ["second-source"]
    history = next(row["values"] for row in related(at=15, includeRetracted=True) if not row["values"]["asserted"])
    assert history["source"] == "urn:invoice:withdrawn" and history["recordedBy"] == "root"
    assert history["recordingRevision"] == retracted["revision"]
    rule("edge-history", "allow", "history")
    write("secPolicy", key="edge-redact", value=None)
    history_rdf = exported_slices(export(at=15, revision=retracted["revision"], includeRetracted=True), retracted["revision"])
    removed, = [row for row in history_rdf if row[VOCAB + "asserted"][0]["@value"] == "false"]
    assert removed[VOCAB + "source"] == [{"@value": "urn:invoice:withdrawn"}]
    assert removed[VOCAB + "recordingRevision"] == [{"@value": str(retracted["revision"]), "@type": XSD + "integer"}]

    def verify_after_snapshot():
        assert related(at=15, revision=corrected["revision"])[0]["values"] == active
        assert related(at=15, revision=first["revision"])[0]["values"]["recordedBy"] == "root"
        assert [row["values"]["assertion"] for row in related(at=15)] == ["second-source"]
        assert [row["values"]["assertion"] for row in related(at=15, version="v3")] == ["next-version"]
        assert export(**coordinates) == rdf
        print("PASS: tenant-, endpoint-, field- and history-authorized RDF assertion export, typed intervals, retractions and snapshot replay")
        print("PASS: named bitemporal assertions, writer and source history, distinct-target cardinality, "
              "endpoint integrity, current policy masking and snapshot recovery")

    return verify_after_snapshot


def verify_assertion_import(request, write, token, api, leader, until, call, start, stop, order_relation, total_field):
    scope = {"tenant": "A", "catalog": "trade", "version": "v3"}
    lookup = {"op": "ontologyAssertions", **scope, "predicate": "supplier-link",
              "entity": "order-1", "direction": "outgoing", "at": 15}
    write("secPolicy", key="rdf-root-export", value={"effect": "allow", "action": "export",
          "role": "security-admin", "table": "*", "columns": "*"})
    write("secIdentity", subject="rdf-importer", value={"tenant": "A", "roles": ["ontology-importer"]})
    for action, table in [("write", "OntologyAssertionImport"), ("write", "OntologyAssertions"),
                          ("read", "*"), ("history", "*")]:
        write("secPolicy", key=f"rdf-{action}-{table.replace('*', 'all')}", value={
            "effect": "allow", "action": action, "role": "ontology-importer", "table": table, "columns": "*"})
    actor = token("rdf-importer")

    def stage(draft, document, syntax="jsonld-expanded-v1", *, base=None, actor=actor):
        if base is None:
            base = call(until(leader), "status")["commit"]
        wire = document if isinstance(document, str) else json.dumps(document, separators=(",", ":"), ensure_ascii=False)
        raw = wire.encode("utf-8")
        chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
        key = {"tenant": scope["tenant"], "draft": draft}
        write("ontologyAssertionImportDraft", **{**scope, **key}, base=base, format=syntax, parts=len(chunks), actor=actor)
        for index, value in enumerate(chunks):
            write("ontologyAssertionImportPart", **key, index=index, hex=value, actor=actor)
        return {"op": "ontologyAssertionImportApply", **key, "ik": f"rdf-apply-{draft}"}

    original, = request(lookup)["rows"]
    source_revision = original["values"]["recordingRevision"]
    jsonld = request({**lookup, "revision": source_revision, "format": "jsonld-expanded-v1"})["document"]
    nquads = request({**lookup, "revision": source_revision, "format": "nquads-v1"})["document"]
    graph_name = "urn:raftdb:assertions:A:trade:v3"
    apply = stage("rdf-round-trip", jsonld)
    request(apply, token("outside"), 403)
    write("secPolicy", key="rdf-write-OntologyAssertions", value=None)
    blocked = request({**apply, "ik": "rdf-apply-blocked"}, actor, 403)
    assert blocked["outcome"] == "rejected: authorization denied" and request(lookup)["rows"] == [original]
    write("secPolicy", key="rdf-write-OntologyAssertions", value={
          "effect": "allow", "action": "write", "role": "ontology-importer", "table": "OntologyAssertions", "columns": "*"})

    elected = until(leader)
    followers = [index for index in range(3) if index != elected]
    for follower in followers:
        stop(follower)
    before = call(elected, "status")["commit"]
    status, rejected = api(elected, apply, actor)
    assert status == 503 and call(elected, "status")["commit"] == before, (status, rejected)
    for follower in followers:
        start(follower)
    installed = request(apply, actor)
    assert installed == request(apply, actor)
    assert installed["sourceGraph"] == graph_name and installed["sourceRevision"] == source_revision
    assert installed["slices"] == 1 and installed["importRevision"] == installed["revision"] > before
    current, = request(lookup)["rows"]
    expected = copy.deepcopy(original)
    expected["values"].update({
        "recordedBy": "rdf-importer", "recordingRevision": installed["importRevision"],
        "importedProvenance": {"graph": graph_name, "sourceRevision": source_revision, "recordedBy": "root",
                               "recordingRevision": source_revision}})
    assert current == expected
    assert request({**lookup, "revision": source_revision})["rows"] == [original]
    write("secPolicy", key="rdf-hide-source", value={"effect": "deny", "action": "read",
          "role": "ontology-importer", "table": "OntologyAssertions", "columns": ["source"]})
    visible, = request(lookup, actor)["rows"]
    assert "importedProvenance" not in visible["values"] and visible["values"]["object"] == "supplier-2"

    applied_quads = request(stage("rdf-round-quads", nquads, "nquads-v1"), actor)
    assert applied_quads["sourceGraph"] == graph_name and applied_quads["importRevision"] > installed["importRevision"]
    present, = request(lookup)["rows"]
    expected["values"]["recordingRevision"] = applied_quads["importRevision"]
    assert present == expected

    lagging = (until(leader) + 1) % 3
    stop(lagging)
    mistyped = copy.deepcopy(jsonld)
    entry = next(node for node in mistyped[0]["@graph"] if node["@id"] != "_:export")
    entry[VOCAB + "recordingRevision"][0]["@type"] = XSD + "decimal"
    unsupported = copy.deepcopy(jsonld)
    unsupported[0]["@context"] = "urn:unsupported:remote-context"
    concealed = copy.deepcopy(jsonld)
    next(node for node in concealed[0]["@graph"] if node["@id"] != "_:export").pop(VOCAB + "recordedBy")
    wrong_graph = copy.deepcopy(jsonld)
    wrong_graph[0]["@id"] = graph_name.replace(":A:", ":B:")
    duplicate = json.dumps(jsonld, separators=(",", ":")).replace(
        f'"@id":"{graph_name}"', f'"@id":"{graph_name}","@id":"{graph_name}"', 1)
    for draft, document in [("rdf-mistyped", mistyped), ("rdf-unsupported", unsupported), ("rdf-concealed", concealed),
                            ("rdf-wrong-graph", wrong_graph), ("rdf-duplicate-key", duplicate)]:
        assert request(stage(draft, document), actor, 409)["outcome"] == "rejected: invalid RDF assertion dataset"
    stale = stage("rdf-stale-basis", jsonld, base=source_revision)
    assert request(stale, actor, 409)["outcome"] == "rejected: stale assertion import revision"

    conflicting = copy.deepcopy(jsonld)
    nodes = conflicting[0]["@graph"]
    header = next(node for node in nodes if node["@id"] == "_:export")
    first = next(node for node in nodes if node["@id"] != "_:export")
    first[VOCAB + "assertion"][0]["@value"] = "aaa-first-import"
    fail = copy.deepcopy(first)
    fail["@id"] = "_:conflict"
    fail[VOCAB + "assertion"][0]["@value"] = "zzz-second-import"
    fail[VOCAB + "object"][0]["@value"] = "supplier-1"
    header[VOCAB + "slice"].append({"@id": fail["@id"]})
    nodes.append(fail)
    rejected = request(stage("rdf-atomic-conflict", conflicting), actor, 409)
    assert rejected["outcome"] == "rejected: temporal referential integrity"
    assert request(lookup)["rows"] == [expected]

    sibling = {**lookup, "entity": "rdf-alias-order"}
    write("secWrite", changes=[{"op": "set", "table": order_relation, "key": sibling["entity"], "from": 0,
          "value": {"tenant": "A", total_field: {"$raftdb.scalar/v1": {"type": "decimal", "value": "0.80"}}}}])
    for assertion in ("rdf-alias-first", "rdf-alias-second"):
        alias_revision = write("ontologyAssert", **scope, assertion=assertion, subject=sibling["entity"],
                               predicate=lookup["predicate"], object="supplier-1", source="urn:test:alias",
                               **{"from": 10, "to": 20})["revision"]
    aliases = request({**sibling, "revision": alias_revision, "format": "jsonld-expanded-v1"})["document"]
    for node in aliases[0]["@graph"]:
        if VOCAB + "object" in node:
            node[VOCAB + "object"][0]["@value"] = "supplier-2"
    moved = request(stage("rdf-move-aliases", aliases), actor)["importRevision"]
    assert [(row["values"]["assertion"], row["values"]["object"], row["values"]["recordingRevision"])
            for row in request(sibling)["rows"]] == [
        ("rdf-alias-first", "supplier-2", moved), ("rdf-alias-second", "supplier-2", moved)]

    interval_lookup = {field: value for field, value in lookup.items() if field != "at"}
    interval_lookup.update({"from": 10, "to": 20})
    split = request({**interval_lookup, "revision": applied_quads["importRevision"], "format": "jsonld-expanded-v1"})
    replayed = request(stage("rdf-disjoint-slices", split["document"]), actor)
    segments = request(interval_lookup)["rows"]
    assert replayed["slices"] == 3
    assert [(row["validFrom"], row["validTo"], row["values"]["importedProvenance"]["recordingRevision"])
            for row in segments] == [(10, 15, source_revision), (15, 16, applied_quads["importRevision"]),
                                     (16, 20, source_revision)]
    identity = {**scope, "subject": "order-1", "predicate": "supplier-link", "assertion": "next-version",
                "object": "supplier-2", "source": "urn:test:retraction", "from": 15, "to": 16}
    original_retraction = write("ontologyRetract", **identity)["revision"]
    retraction = request({**lookup, "revision": original_retraction, "includeRetracted": True, "format": "nquads-v1"})
    no_match = request(stage("rdf-retraction-without-match", retraction["document"], "nquads-v1"), actor, 409)
    assert no_match["outcome"] == "rejected: temporal referential integrity"
    write("ontologyAssert", **identity)
    applied_retraction = request(stage("rdf-retraction", retraction["document"], "nquads-v1"), actor)
    assert request(lookup)["rows"] == []
    retracted, = request({**lookup, "includeRetracted": True})["rows"]
    assert retracted["values"]["asserted"] is False
    assert retracted["values"]["recordingRevision"] == applied_retraction["importRevision"]
    assert retracted["values"]["importedProvenance"]["recordingRevision"] == original_retraction

    maximum_time = 8_640_000_000_000_000
    boundary = {**identity, "assertion": "maximum-valid-time", "object": "supplier-1", "from": maximum_time}
    boundary.pop("to")
    boundary_revision = write("ontologyAssert", **boundary)["revision"]
    point = {**lookup, "at": maximum_time}
    last_point = request({**point, "revision": boundary_revision, "format": "jsonld-expanded-v1"})
    boundary_import = request(stage("rdf-maximum-time", last_point["document"]), actor)["importRevision"]
    final_row, = request(point)["rows"]
    assert (final_row["validFrom"], final_row["validTo"]) == (maximum_time, maximum_time+1)
    assert final_row["values"]["recordingRevision"] == boundary_import
    compacted = call(until(leader), "compact")["base"]
    start(lagging)
    until(lambda: True if call(lagging, "status")["base"] >= compacted else None)
    assert compacted >= boundary_import
    print("PASS: trusted JSON-LD and N-Quads assertion import, exact history and provenance, strict profile, "
          "authorization, atomic rollback, idempotency and quorum retry")
