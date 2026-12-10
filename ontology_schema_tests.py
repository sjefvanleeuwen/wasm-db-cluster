"""Exercise published ontology schemas through the normal HTTPS Raft pipeline."""

from ontology_catalog_tests import encoded_parts
from ontology_assertions_tests import verify_assertions, verify_assertion_import


def verify_schema(api, token, leader, until, call, start, stop):
    root = token("root")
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
        return request({"op": op, "ik": f"schema-suite-{counter:04}", **fields}, actor, status)

    def model(version, definition):
        chunks = encoded_parts(definition)
        write("ontologyDraft", tenant="A", draft=version, catalog="trade", version=version,
              parts=len(chunks), source="urn:raftdb:trade")
        for index, value in enumerate(chunks):
            write("ontologyPart", tenant="A", draft=version, index=index, hex=value)
        for op in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
            result = write(op, tenant="A", draft=version)
        return result["publicationRevision"]

    def stage(version, draft, mapping=None):
        chunks = encoded_parts(mapping) if mapping is not None else []
        write("ontologySchemaDraft", tenant="A", draft=draft, catalog="trade", version=version, parts=len(chunks))
        for index, value in enumerate(chunks):
            write("ontologySchemaPart", tenant="A", draft=draft, index=index, hex=value)

    def preview(draft, *, status=200, **state):
        return request({"op": "ontologySchemaPreview", "tenant": "A", "draft": draft, **state}, status=status)

    def get(version, *, actor=root, status=200, **state):
        return request({"op": "ontologySchemaGet", "tenant": "A", "catalog": "trade",
                        "version": version, **state}, actor, status)

    def change(relation, entity, row, start):
        return {"op": "set", "table": relation, "key": entity, "value": row, "from": start}

    def rows(relation, *, actor=root, **scope):
        result = request({"op": "query", "plan": {"op": "scan", "table": relation}, **scope}, actor)
        return [entry["values"] for entry in result["rows"]]

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    for action in ("read", "history", "write"):
        write("secPolicy", key=f"schema-{action}", value={"effect": "allow", "action": action,
              "role": "security-admin", "table": "*", "columns": "*"})
    write("secIdentity", subject="outside", value={"tenant": "B", "roles": ["ontology-publisher", "security-admin"]})
    foreign = token("outside")
    write("secIdentity", subject="schema-admin", value={"tenant": "A", "roles": ["ontology-publisher"]})
    schema_admin = token("schema-admin")

    first = {
        "classes": [{"id": "order", "name": "Order"}],
        "properties": [{"id": "total", "class": "order", "name": "Total", "type": "decimal",
                        "required": True, "unique": True}],
        "relationships": [], "rules": [],
    }
    v1 = model("v1", first)
    stage("v1", "create-v1")
    plan = preview("create-v1")
    assert plan["publicationRevision"] == v1 and plan == preview("create-v1", revision=plan["base"])
    desc = plan["classes"]["order"]
    relation, field = desc["relation"], desc["properties"][0]["field"]
    assert desc["key"] == ["tenant", "entityKey"] and rows(relation) == []
    get("v1", status=404)
    get("v1", actor=foreign, status=403)
    write("ontologySchemaApply", tenant="A", draft="create-v1", base=plan["base"], actor=foreign, status=403)

    elected = until(leader)
    followers = [i for i in range(3) if i != elected]
    for follower in followers:
        stop(follower)
    before = call(elected, "status")["commit"]
    commit = {"op": "ontologySchemaApply", "tenant": "A", "draft": "create-v1",
              "base": plan["base"], "ik": "schema-commit-v1"}
    status, response = api(elected, commit, schema_admin)
    assert status == 503 and call(elected, "status")["commit"] == before, (status, response)
    start(followers[0])
    applied = request(commit, schema_admin)
    again = request(commit, schema_admin)
    assert applied["schemaRevision"] == again["schemaRevision"] and applied["schemaRevision"] > before
    distinct = write("ontologySchemaApply", tenant="A", draft="create-v1", base=plan["base"])
    assert distinct["schemaRevision"] == applied["schemaRevision"]
    current = get("v1")
    assert current["publisher"] == "schema-admin" and current["classes"] == plan["classes"]
    get("v1", revision=applied["schemaRevision"]-1, status=404)

    good = {"tenant": "A", field: scalar("decimal", "0.10")}
    bad = write("secWrite", changes=[change(relation, "order-1", {"tenant": "A"}, 0)], status=409)
    assert bad["outcome"] == "rejected: ontology schema constraint" and rows(relation) == []
    bad = write("secWrite", changes=[change(relation, "order-1", {"tenant": "A", field: "0.10"}, 0)], status=409)
    assert bad["outcome"] == "rejected: ontology schema constraint"
    accepted = write("secWrite", changes=[change(relation, "order-1", good, 0)])
    assert rows(relation, at=10) == [good]
    assert rows(relation, revision=accepted["revision"]-1, at=10) == []
    bad = write("secWrite", changes=[change(relation, "order-2", {
        "tenant": "A", field: scalar("decimal", "0.100")}, 0)], status=409)
    assert bad["outcome"] == "rejected: ontology schema constraint" and rows(relation) == [good]
    bad = write("secWrite", actor=foreign, changes=[change(relation, "own-b", {
        "tenant": "B", field: scalar("decimal", "1.20")}, 0)], status=409)
    assert bad["outcome"] == "rejected: ontology schema constraint" and rows(relation, actor=foreign) == []

    before_legacy = write("secWrite", changes=[change("legacySupplier", "supplier-1", {
        "tenant": "A", "oldName": "Office supply", "original": True}, 0)])
    second = {**first, "classes": [*first["classes"], {"id": "supplier", "name": "Supplier"}],
              "properties": [*first["properties"], {"id": "name", "class": "supplier", "name": "Name",
                                                      "type": "string", "required": True}],
              "relationships": [{"id": "supplier-link", "name": "Supplied by", "source": "order", "target": "supplier",
                                 "maxTargets": 1}]}
    model("v2", second)
    stage("v2", "bad-v2", {"supplier": {"relation": "legacySupplier", "fields": {"name": "original"}}})
    invalid = write("ontologySchemaApply", tenant="A", draft="bad-v2", base=call(until(leader), "status")["commit"], status=409)
    assert invalid["outcome"] == "rejected: invalid ontology schema"
    get("v2", status=404)
    stage("v2", "adopt-v2", {"supplier": {"relation": "legacySupplier", "fields": {"name": "oldName"}}})
    next_plan = preview("adopt-v2")
    assert next_plan["classes"]["order"] == desc and next_plan["relationships"] == second["relationships"]
    installed = write("ontologySchemaApply", tenant="A", draft="adopt-v2", base=next_plan["base"])
    assert get("v2")["schemaRevision"] == installed["schemaRevision"]
    assert get("v1") == current
    assert preview("adopt-v2")["classes"] == next_plan["classes"]
    preview("bad-v2", status=400)
    assert rows("legacySupplier", revision=before_legacy["revision"], at=5) == [
        {"tenant": "A", "oldName": "Office supply", "original": True}]
    bad = write("secWrite", changes=[change("legacySupplier", "supplier-1", {
        "tenant": "A", "oldName": 5}, 0)], status=409)
    assert bad["outcome"] == "rejected: ontology schema constraint"
    write("secWrite", changes=[change("legacySupplier", "supplier-1", {
        "tenant": "A", "oldName": "Replacement", "original": True}, 10)])
    assert rows("legacySupplier", at=10) == [{"tenant": "A", "oldName": "Replacement", "original": True}]
    assert rows("legacySupplier", revision=before_legacy["revision"], at=10)[0]["oldName"] == "Office supply"
    model("v3", second)
    stage("v3", "adopt-v3", {"supplier": {"relation": "legacySupplier", "fields": {"name": "oldName"}}})
    next_version = preview("adopt-v3")
    write("ontologySchemaApply", tenant="A", draft="adopt-v3", base=next_version["base"])
    assert get("v3")["classes"] == next_plan["classes"]
    verify_after_snapshot = verify_assertions(request, write, token, relation, "legacySupplier")

    elected = until(leader)
    compacted = call(elected, "compact")["base"]
    assert compacted >= installed["schemaRevision"]
    start(followers[1])
    until(lambda: True if call(followers[1], "status")["base"] >= compacted else None)
    stop(elected)
    assert get("v1") == current and get("v2")["schemaRevision"] == installed["schemaRevision"]
    assert rows(relation) == [good]
    verify_after_snapshot()
    start(elected)
    verify_assertion_import(request, write, token, api, leader, until, call, start, stop, relation, field)
    write("secIdentity", subject="schema-admin", value={"tenant": "B", "roles": ["ontology-publisher"]})
    request(commit, schema_admin, 403)
    print("PASS: ontology schema preview, atomic adoption, typed first ingestion, legacy history and quorum/snapshot recovery")
