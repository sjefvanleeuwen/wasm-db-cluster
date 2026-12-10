"""Exercise reviewed consumer migrations over the verified split fixture."""

from ontology_catalog_tests import encoded_parts


def verify_migration(request, write, token, scope, base, api, leader, until, call, start, stop):
    root = token("root")
    write("secIdentity", subject="migration-reviewer", value={"tenant": "A", "roles": ["ontology-reviewer"]})
    reviewer = token("migration-reviewer")
    write("ontologySchemaDraft", **scope, draft="install-v2", version="v2", parts=0)
    preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "install-v2"})
    write("ontologySchemaApply", tenant="A", draft="install-v2", base=preview["base"])

    manifest = {"catalog": scope["catalog"], "consumer": "purchasing-app", "fromConsumer": "client-v1",
                "toConsumer": "client-v2", "baseVersion": "v1", "targetVersion": "v2", "baseRevision": base,
                "bindings": {"supplier-link": "domestic-supplier"}}

    def stage(draft, contents):
        parts = encoded_parts(contents)
        write("ontologyMigrationDraft", tenant="A", draft=draft, parts=len(parts))
        for index, value in enumerate(parts):
            write("ontologyMigrationPart", tenant="A", draft=draft, index=index, hex=value)

    def get(draft="migration", status=200, **fields):
        return request({"op": "ontologyMigrationGet", "tenant": "A", "draft": draft, **fields}, status=status)

    def activation(status=200, **fields):
        return request({"op": "ontologyConsumerActivation", **scope, "consumer": manifest["consumer"], **fields}, status=status)

    source = ["consumer", "client-v1", "purchasing-app"]
    target = ["consumer", "client-v2", "purchasing-app"]
    get(status=404)
    activation(status=404)
    stage("unmapped", {**manifest, "bindings": {}})
    rejected = write("ontologyMigrationReview", tenant="A", draft="unmapped", actor=reviewer, status=409)
    assert rejected["outcome"] == "rejected: invalid ontology migration"

    stage("migration", manifest)
    assert write("ontologyMigrationApply", tenant="A", draft="migration", status=409)["outcome"] == (
        "rejected: ontology migration not reviewed")
    review = write("ontologyMigrationReview", tenant="A", draft="migration", actor=reviewer)
    stage("competing", {**manifest, "toConsumer": "client-v3"})
    write("ontologyMigrationReview", tenant="A", draft="competing", actor=reviewer)
    get(status=404)
    activation(status=404)

    commit = {"op": "ontologyMigrationApply", "tenant": "A", "draft": "migration", "ik": "apply-migration-once"}
    elected = until(leader)
    followers = [i for i in range(3) if i != elected]
    for follower in followers:
        stop(follower)
    before = call(elected, "status")["commit"]
    code, response = api(elected, commit, root)
    assert code == 503 and call(elected, "status")["commit"] == before, (code, response)
    start(followers[0])
    received = request(commit)
    exact = request(commit)
    repeat = write("ontologyMigrationApply", tenant="A", draft="migration")
    applied = get()
    assert before < applied["migrationRevision"] == received["migrationRevision"] == exact["migrationRevision"] == repeat["migrationRevision"]
    assert applied["author"] == applied["publisher"] == "root"
    assert applied["reviewer"] == "migration-reviewer" and applied["reviewedAt"] == review["revision"]
    assert applied["fromConsumer"] == source and applied["toConsumer"] == target
    assert applied["targets"] == [["property", "v2", "total"], ["relationship", "v2", "domestic-supplier"]]
    assert activation() == applied
    get(revision=applied["migrationRevision"] - 1, status=404)
    activation(revision=applied["migrationRevision"] - 1, status=404)
    write("ontologyMigrationApply", tenant="A", draft="competing", status=409)
    get("competing", status=404)
    write("ontologyDependencyRegister", **scope, visibility="tenant", status=409,
          **{"from": target, "to": ["relationship", "v2", "external-supplier"]})

    def trace(node):
        return request({"op": "ontologyDependencyTrace", **scope, "node": node, "direction": "forward"})

    assert any(p["nodes"] == [source, ["relationship", "v1", "supplier-link"]] for p in trace(source)["paths"])
    assert any(p["nodes"] == [target, ["relationship", "v2", "domestic-supplier"]] for p in trace(target)["paths"])
    historical = request({"op": "ontologyAssertions", **scope, "version": "v1", "predicate": "supplier-link",
                          "direction": "outgoing", "entity": "order-1", "at": 8, "revision": base})
    assert historical["rows"][0]["values"]["source"] == "urn:invoice:01"

    elected = until(leader)
    compacted = call(elected, "compact")["base"]
    assert compacted >= applied["migrationRevision"]
    start(followers[1])
    until(lambda: True if call(followers[1], "status")["base"] >= compacted else None)
    stop(elected)
    assert get() == activation() == applied
    assert trace(source)["complete"] and trace(target)["complete"]
    start(elected)
    print("PASS: reviewed ontology migration, frozen versioned contracts, quorum retry and snapshot recovery")
