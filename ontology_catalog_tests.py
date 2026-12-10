"""Verify the replicated ontology catalog through authenticated HTTPS."""

import json


def encoded_parts(model):
    data = json.dumps(model, ensure_ascii=False, separators=(",", ":")).encode()
    return [data[i:i+96].hex() for i in range(0, len(data), 96)]


def verify_catalog(api, token, leader, until, call, start, stop, temporal_record):
    root = token("root")
    sequence = 0

    def request(body, actor, status):
        def attempt():
            node = leader()
            if node is None:
                return None
            code, reply = api(node, body, actor)
            if code == 503 and reply.get("error") in (
                "Leader/quorum unavailable",
                "Quorum unavailable; retry with same idempotency key",
            ):
                return None
            assert code == status, (body["op"], code, reply, status)
            return reply
        return until(attempt)

    def write(op, actor, status=200, ik=None, **fields):
        nonlocal sequence
        sequence += 1
        body = {"op": op, "ik": ik or f"ontology-suite-{sequence:04}", **fields}
        return request(body, actor, status)

    for user, tenant, roles in (
        ("model-author", "A", ["ontology-author"]),
        ("model-reviewer", "A", ["ontology-reviewer"]),
        ("model-publisher", "A", ["ontology-publisher"]),
        ("model-reader", "A", ["ontology-reader"]),
        ("tenant-b-author", "B", ["ontology-author", "ontology-reviewer", "ontology-publisher"]),
    ):
        write("secIdentity", root, subject=user, value={"tenant": tenant, "roles": roles})
    author, reviewer, publisher, reader, other = [
        token(user) for user in ("model-author", "model-reviewer", "model-publisher", "model-reader", "tenant-b-author")
    ]

    def version(actor, name, status=200, tenant="A", **state):
        return request({"op": "ontologyGet", "tenant": tenant, "catalog": "purchasing",
                        "version": name, **state}, actor, status)

    def draft_status(actor, draft, status=200, tenant="A"):
        return request({"op": "ontologyDraftStatus", "tenant": tenant, "draft": draft}, actor, status)

    def create(actor, draft, name, chunks, tenant="A"):
        return write("ontologyDraft", actor, tenant=tenant, draft=draft, catalog="purchasing",
                     version=name, parts=len(chunks), source=f"urn:sintrilis:example:{name}")

    def upload(actor, draft, chunks, tenant="A", first=0):
        for index, value in enumerate(chunks[first:], first):
            write("ontologyPart", actor, tenant=tenant, draft=draft, index=index, hex=value)

    def approved(actor, approver, draft, name, model, tenant="A"):
        chunks = encoded_parts(model)
        create(actor, draft, name, chunks, tenant)
        upload(actor, draft, chunks, tenant)
        write("ontologyValidate", actor, tenant=tenant, draft=draft)
        write("ontologyReview", approver, tenant=tenant, draft=draft)

    model = {
        "classes": [
            {"id": "supplier", "name": "Fournisseur d’équipement"},
            {"id": "organization", "name": "Organization"},
            {"id": "order", "name": "Purchase order"},
        ],
        "properties": [
            {"id": "delivery-date", "name": "Delivery date", "class": "order", "type": "date"},
            {"id": "order-total", "name": "Order total", "class": "order", "type": "decimal"},
        ],
        "relationships": [
            {"id": "supplied-by", "name": "Supplied by", "source": "order", "target": "supplier"},
            {"id": "partner", "name": "Partner", "source": "order", "target": "supplier"},
        ],
        "rules": [
            {"id": "supplier-is-organization", "kind": "subclass", "child": "supplier", "parent": "organization"},
            {"id": "supplier-is-partner", "kind": "subproperty", "child": "supplied-by", "parent": "partner"},
        ],
    }
    data = encoded_parts(model)
    assert len(data) > 5
    expected = {group: sorted(terms, key=lambda term: term["id"]) for group, terms in model.items()}
    # One replica misses the entire catalog history and later catches up from
    # a snapshot containing its private records and rejected command receipts.
    initial_leader = until(leader)
    lagging = next(i for i in range(3) if i != initial_leader)
    stop(lagging)
    create(author, "first", "v1", data)
    version(reader, "v1", 404)
    draft_status(reader, "first", 403)
    draft_status(other, "first", 403)
    write("ontologyPart", author, tenant="A", draft="first", index=0, hex=data[0], ik="catalog-first-part")
    write("ontologyPart", author, tenant="A", draft="first", index=0, hex=data[0], ik="catalog-first-part")
    bad = write("ontologyPart", author, tenant="A", draft="first", index=0, hex="01", ik="catalog-first-part", status=409)
    assert bad["outcome"] == "rejected: idempotency key conflict"
    bad = write("ontologyPart", author, tenant="A", draft="first", index=0, hex="01", status=409)
    assert bad["outcome"] == "rejected: ontology catalog conflict"
    pending = draft_status(author, "first")
    assert pending["partsReceived"] == 1 and "definition" not in pending
    incomplete = write("ontologyValidate", author, tenant="A", draft="first", status=409)
    assert incomplete["outcome"] == "rejected: incomplete ontology draft"
    write("ontologyReview", reviewer, tenant="A", draft="first", status=409)
    upload(author, "first", data, first=1)
    write("ontologyValidate", author, tenant="A", draft="first")
    assert draft_status(reviewer, "first")["definition"] == expected
    write("ontologyPublish", publisher, tenant="A", draft="first", status=409)
    write("ontologyReview", author, tenant="A", draft="first", status=403)
    write("ontologyReview", reviewer, tenant="A", draft="first")
    version(reader, "v1", 404)
    write("ontologyPublish", other, tenant="A", draft="first", status=403)

    only = until(leader)
    remaining_follower = next(i for i in range(3) if i not in (only, lagging))
    committed = call(only, "status")["commit"]
    stop(remaining_follower)
    code, reply = api(only, {"op": "ontologyPublish", "tenant": "A", "draft": "first",
                             "ik": "catalog-publish-1"}, publisher)
    assert code == 503, (code, reply)
    assert call(only, "status")["commit"] == committed
    start(remaining_follower)
    first = write("ontologyPublish", publisher, tenant="A", draft="first", ik="catalog-publish-1")
    assert committed < first["publicationRevision"] <= first["revision"]
    repeated = write("ontologyPublish", publisher, tenant="A", draft="first", ik="catalog-publish-1")
    assert repeated["publicationRevision"] == first["publicationRevision"]
    again = write("ontologyPublish", publisher, tenant="A", draft="first")
    assert again["publicationRevision"] == first["publicationRevision"]
    v1 = version(reader, "v1")
    assert v1 == {
        "tenant": "A", "catalog": "purchasing", "version": "v1",
        "publicationRevision": first["publicationRevision"],
        "author": "model-author", "reviewer": "model-reviewer",
        "publisher": "model-publisher", "source": "urn:sintrilis:example:v1",
        "definition": expected,
    }
    version(other, "v1", 403)
    version(root, "v1", 403, tenant="B")
    version(reader, "v1", 404, revision=v1["publicationRevision"]-1)
    assert version(reader, "v1", revision=v1["publicationRevision"]) == v1
    denied = request({"op": "query", "plan": {"op": "scan", "table": "@ontology/versions"}}, root, 400)
    assert "error" in denied

    changed = {**model, "classes": [dict(term) for term in model["classes"]]}
    changed["classes"][0]["name"] = "Supplier"
    approved(author, reviewer, "conflict-v1", "v1", changed)
    conflict = write("ontologyPublish", publisher, tenant="A", draft="conflict-v1", status=409)
    assert conflict["outcome"] == "rejected: ontology catalog conflict"

    approved(author, reviewer, "second", "v2", changed)
    write("ontologyPublish", publisher, tenant="A", draft="second")
    assert version(reader, "v1") == v1
    v2 = version(reader, "v2")
    assert next(t for t in v2["definition"]["classes"] if t["id"] == "supplier")["name"] == "Supplier"
    assert v2["publicationRevision"] > v1["publicationRevision"]
    reused_id = {**model, "properties":[*model["properties"], {
        "id": "supplier", "name": "Supplier note", "class": "order", "type": "string"}],
        "classes": [c for c in model["classes"] if c["id"] != "supplier"],
        "relationships": [], "rules": []}
    bad_parts = encoded_parts(reused_id)
    create(author, "reused-id", "v3", bad_parts)
    upload(author, "reused-id", bad_parts)
    assert write("ontologyValidate", author, tenant="A", draft="reused-id", status=409)["outcome"] == (
        "rejected: ontology catalog conflict")
    invalid = {**model, "relationships":[{"id":"broken", "name":"Broken link", "source":"order", "target":"unknown"}]}
    invalid_parts = encoded_parts(invalid)
    create(author, "invalid", "v3", invalid_parts)
    upload(author, "invalid", invalid_parts)
    assert write("ontologyValidate", author, tenant="A", draft="invalid", status=409)["outcome"] == (
        "rejected: invalid ontology definition")
    write("ontologyReview", reviewer, tenant="A", draft="invalid", status=409)
    version(reader, "v3", 404)

    approved(other, other, "first", "v1", changed, tenant="B")
    write("ontologyPublish", other, tenant="B", draft="first")
    tenant_b = version(other, "v1", tenant="B")
    assert tenant_b["tenant"] == "B" and tenant_b["author"] == "tenant-b-author"
    assert version(reader, "v1") == v1

    from ontology_reasoning_tests import verify_reasoning
    verify_after_snapshot = verify_reasoning(request, token, temporal_record)

    leader_before = until(leader)
    compacted = call(leader_before, "compact")
    assert compacted["base"] >= v2["publicationRevision"], compacted
    start(lagging)
    until(lambda: True if call(lagging, "status")["base"] >= compacted["base"] else None)
    stop(leader_before)
    assert version(reader, "v1") == v1 and version(reader, "v2") == v2
    verify_after_snapshot()
    start(leader_before)

    write("secIdentity", root, subject="model-reader", value=None)
    version(reader, "v1", 403, revision=v1["publicationRevision"])
    write("secIdentity", root, subject="model-publisher", value={"tenant": "B", "roles": ["ontology-publisher"]})
    write("ontologyPublish", publisher, tenant="A", draft="first", ik="catalog-publish-1", status=403)
    write("secIdentity", root, subject="model-publisher", value={"tenant": "A", "roles": []})
    write("ontologyPublish", publisher, tenant="A", draft="first", ik="catalog-publish-1", status=403)
    print("PASS: authenticated ontology drafts, atomic immutable publication, stable IDs, tenant isolation, snapshot catch-up and policy revocation")
