"""Exercise authoritative dependencies, registered consumers and compatibility over HTTPS."""

from ontology_catalog_tests import encoded_parts


def verify_dependencies(api, token, leader, until, call, start, stop):
    root = token("root")
    catalog = {"tenant": "A", "catalog": "purchasing"}
    counter = 0

    def request(body, actor=root, status=200):
        def attempt():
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
        return until(attempt)

    def write(op, *, actor=root, status=200, **fields):
        nonlocal counter
        counter += 1
        return request({"op": op, "ik": f"dependency-{counter:04}", **fields}, actor, status)

    def publish(version, contents):
        parts = encoded_parts(contents)
        write("ontologyDraft", **catalog, draft=version, version=version, source="urn:test:purchases", parts=len(parts))
        for index, value in enumerate(parts):
            write("ontologyPart", tenant="A", draft=version, index=index, hex=value)
        for op in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
            write(op, tenant="A", draft=version)

    def register(source, target, *, visibility="tenant", actor=root, status=200):
        return write("ontologyDependencyRegister", **catalog, actor=actor, status=status,
                     visibility=visibility, **{"from": source, "to": target})

    def trace(node, *, direction="forward", actor=root, status=200, **fields):
        return request({"op": "ontologyDependencyTrace", **catalog, "node": node,
                        "direction": direction, **fields}, actor, status)

    def compare(node, version, actor=root):
        return request({"op": "ontologyDependencyCompatibility", **catalog, "node": node, "version": version}, actor)

    write("secIdentity", subject="dependency-reader", value={"tenant": "A", "roles": ["ontology-reader"]})
    write("secIdentity", subject="dependency-outsider", value={"tenant": "B", "roles": ["ontology-reader"]})
    write("secIdentity", subject="dependency-publisher", value={"tenant": "A", "roles": ["ontology-publisher"]})
    reader = token("dependency-reader")
    outsider = token("dependency-outsider")
    publisher = token("dependency-publisher")
    full_id = "L" * 48
    write("secIdentity", subject=full_id, value={"tenant": full_id, "roles": ["ontology-publisher"]})
    request({"op": "ontologyDependencyRegister", "tenant": full_id, "catalog": full_id, "ik": "k" * 64,
             "from": ["consumer", full_id, full_id], "to": ["relationship", full_id, full_id],
             "visibility": "owner"}, token(full_id))
    v1 = {
        "classes": [{"id": "part", "name": "Part"}, {"id": "item", "name": "Item"}],
        "properties": [{"id": "price", "class": "part", "name": "Price", "type": "decimal"}],
        "relationships": [{"id": "uses", "source": "part", "target": "item", "name": "Uses"}],
        "rules": [{"id": "subtype", "kind": "subclass", "child": "part", "parent": "item"}],
    }
    elected = until(leader)
    lagging = next(i for i in range(3) if i != elected)
    stop(lagging)
    publish("v1", v1)
    write("ontologySchemaDraft", **catalog, draft="new-schema", version="v1", parts=0)
    preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "new-schema"})
    installed = write("ontologySchemaApply", tenant="A", draft="new-schema", base=preview["base"])

    ui = ["consumer", "screen-v1", "purchase-screen"]
    work = ["consumer", "process-v3", "purchase-approval"]
    secret = ["consumer", "rev-1", "private-worker"]
    missing = ["consumer", "rev-1", "anticipated-logic"]
    part = ["class", "v1", "part"]
    rule = ["rule", "v1", "subtype"]
    price = ["property", "v1", "price"]
    schema = ["schema", "v1", "purchasing"]
    forecast = ["property", "v2", "forecast"]
    register(part, price, status=400)
    register(work, rule, actor=reader, status=403)
    repeatable = {"op": "ontologyDependencyRegister", **catalog, "ik": "dependency-register-work-rule",
                  "from": work, "to": rule, "visibility": "tenant"}
    registered = request(repeatable, publisher)
    request(repeatable, publisher)
    bad_key = request({**repeatable, "to": price}, publisher, 409)
    assert bad_key["outcome"] == "rejected: idempotency key conflict"
    register(ui, work)
    register(work, ui, actor=publisher)
    register(work, rule, actor=publisher)
    conflict = register(work, rule, visibility="owner", actor=publisher, status=409)
    assert conflict["outcome"] == "rejected: ontology dependency conflict"
    register(secret, price, visibility="owner", actor=publisher)
    register(work, secret, actor=publisher)
    register(missing, forecast)
    missing_before = trace(missing)
    assert missing_before["paths"] == [{"nodes": [missing, forecast], "status": "unresolved"}]
    assert not missing_before["complete"]

    forward = trace(ui, actor=reader)
    assert {"nodes": [ui, work, rule, part], "status": "resolved"} in forward["paths"]
    assert {"nodes": [ui, work, ui], "status": "cycle"} in forward["paths"] and forward["complete"]
    assert len([p for p in forward["paths"] if p["nodes"] == [ui, work, rule]]) == 1
    assert not trace(ui, depth=1)["complete"] and not trace(ui, limit=1)["complete"]
    trace(ui, actor=outsider, status=403)
    trace(work, revision=registered["revision"] - 1, status=404)
    trace(secret, actor=reader, status=404)
    reverse = trace(part, direction="reverse", actor=reader)
    assert {"nodes": [part, rule, work, ui], "status": "resolved"} in reverse["paths"]
    assert any(p["nodes"] == [part, schema] for p in reverse["paths"])
    assert not any(secret in p["nodes"] for p in trace(price, direction="reverse", actor=reader)["paths"])
    assert any(secret in p["nodes"] for p in trace(price, direction="reverse", actor=publisher)["paths"])

    v2 = {**v1, "classes": [{"id": "part", "name": "Component"}, v1["classes"][1]],
          "properties": [*v1["properties"], {"id": "forecast", "class": "part", "name": "Forecast", "type": "decimal"}]}
    publish("v2", v2)
    second = compare(ui, "v2")["compatibility"]
    assert second["compatible"] and second["verified"]
    assert {"path": [ui, work, rule, part], "status": "renamed"} in second["changes"]
    masked = compare(ui, "v2", reader)["compatibility"]
    assert not masked["compatible"] and not masked["verified"]
    assert not any(secret in change["path"] for change in masked["changes"])
    assert trace(missing, revision=missing_before["revision"]) == missing_before
    assert trace(missing)["complete"]
    older = compare(missing, "v1")["compatibility"]
    assert older["targetAvailable"] and older["verified"] and not older["compatible"]
    assert {"path": [missing, forecast], "status": "missing"} in older["changes"]
    v3 = {**v2, "rules": []}
    publish("v3", v3)
    broken = compare(ui, "v3")["compatibility"]
    assert not broken["compatible"] and {"path": [ui, work, rule], "status": "missing"} in broken["changes"]
    assert trace(ui, revision=forward["revision"], actor=reader) == forward

    elected = until(leader)
    compacted = call(elected, "compact")["base"]
    assert compacted >= installed["schemaRevision"]
    start(lagging)
    until(lambda: True if call(lagging, "status")["base"] >= compacted else None)
    stop(elected)
    assert trace(ui, revision=forward["revision"], actor=reader) == forward
    assert compare(ui, "v3")["compatibility"] == broken
    start(elected)
    write("secIdentity", subject="dependency-publisher", value={"tenant": "B", "roles": ["ontology-publisher"]})
    trace(secret, actor=publisher, status=403)
    print("PASS: authoritative dependency paths, private consumers, pinned compatibility and snapshot recovery")
