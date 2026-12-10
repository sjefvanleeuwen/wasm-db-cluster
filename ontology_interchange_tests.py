"""Verify offline RDF and JSON-LD model round trips through authenticated Raft."""

import json


OWL = "http://www.w3.org/2002/07/owl#"
RDFS = "http://www.w3.org/2000/01/rdf-schema#"
SH = "http://www.w3.org/ns/shacl#"
XSD = "http://www.w3.org/2001/XMLSchema#"
BASE = "urn:market:"
MODEL = BASE + "model-graph"
SHAPES = BASE + "shape-graph"


def ref(identifier):
    return {"@id": identifier}


def literal(value, datatype=None):
    return {"@value": value, **({"@type": datatype} if datatype else {})}


def fixture():
    return [
        {"@id": MODEL, "@graph": [
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "express-order", "@type": [OWL + "Class"], RDFS + "subClassOf": [ref(BASE + "order")]},
            {"@id": BASE + "supplier", "@type": [OWL + "Class"],
             RDFS + "subClassOf": [ref(BASE + "vendor")],
             RDFS + "label": [{"@value": "Fournisseur d’équipement", "@language": "FR"}]},
            {"@id": BASE + "vendor", "@type": [OWL + "Class"],
             OWL + "equivalentClass": [ref(BASE + "provider")]},
            {"@id": BASE + "provider", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplied-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")],
             OWL + "inverseOf": [ref(BASE + "supplies")]},
            {"@id": BASE + "supplies", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "supplier")], RDFS + "range": [ref(BASE + "order")]},
            {"@id": BASE + "order-total", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "decimal")]},
            {"@id": BASE + "note", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "ontology", "@type": [OWL + "Ontology"],
             "http://purl.org/dc/terms/created": [literal("2026-02-13T10:01:02.123456789Z", XSD + "dateTimeStamp")],
             "http://www.w3.org/ns/prov#wasDerivedFrom": [ref("urn:input:business-model")]},
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"], SH + "targetClass": [ref(BASE + "order")],
             SH + "property": [ref("_:supplier-count")]},
            {"@id": "_:supplier-count", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "supplied-by")], SH + "class": [ref(BASE + "provider")],
             SH + "minCount": [literal("1", XSD + "integer")], SH + "maxCount": [literal("1", XSD + "integer")]},
        ]},
    ]


def verify_interchange(api, token, leader, until, call, start, stop):
    root = token("root")
    counter = 0
    scope = {"tenant": "A", "catalog": "market", "version": "v1"}

    def request(body, status=200, actor=root):
        def attempt():
            node = leader()
            if node is None:
                return None
            actual, result = api(node, body, actor)
            if actual == 503 and result.get("error") in (
                "Leader/quorum unavailable", "Quorum unavailable; retry with same idempotency key"
            ):
                return None
            assert actual == status, (body, actual, status, result)
            return result
        return until(attempt)

    def write(op, status=200, **fields):
        nonlocal counter
        counter += 1
        return request({"op": op, "ik": f"interchange-{counter:04}", **fields}, status)

    def draft(name, version, document, syntax="jsonld-expanded-v1"):
        encoded = (json.dumps(document, ensure_ascii=False, separators=(",", ":"))
                   if isinstance(document, list) else document).encode("utf-8")
        chunks = [encoded[i:i+96].hex() for i in range(0, len(encoded), 96)]
        write("ontologyDraft", tenant="A", catalog=scope["catalog"], version=version, draft=name,
              parts=len(chunks), format=syntax, source="urn:source:market")
        for index, chunk in enumerate(chunks):
            write("ontologyPart", tenant="A", draft=name, index=index, hex=chunk)
        return request({"op": "ontologyInterchangePreview", "tenant": "A", "draft": name})

    def publish(name):
        for op in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
            result = write(op, tenant="A", draft=name)
        return result["publicationRevision"]

    invalid = fixture()
    invalid[0]["@graph"][0][OWL + "sameAs"] = [ref(BASE + "supplier")]
    unsupported = draft("unsupported-rdf", "v-unused", invalid)
    assert unsupported["supported"] is False and OWL + "sameAs" in unsupported["diagnostic"]
    rejected = write("ontologyValidate", 409, tenant="A", draft="unsupported-rdf")
    assert rejected["outcome"] == "rejected: invalid ontology definition"

    preview = draft("market-jsonld", "v1", fixture())
    assert preview["supported"] and preview["identifiers"]["supplier"] == BASE + "supplier"
    shape = preview["shapes"][0]
    assert (shape["graph"], shape["shapeIri"], shape["propertyShape"], shape["class"], shape["predicate"],
            shape["valueClass"], shape["minCount"], shape["maxCount"]) == (
        SHAPES, BASE + "order-shape", "_:supplier-count", "order", "supplied-by", "provider", 1, 1
    )
    assert {prop["id"]: prop["type"] for prop in preview["definition"]["properties"]} == {"note": "string", "order-total": "decimal"}
    assert [rule["kind"] for rule in preview["definition"]["rules"]].count("inverse") == 1
    assert {(rule["child"], rule["parent"]) for rule in preview["definition"]["rules"]
            if rule["kind"] == "subclass"} == {
        ("supplier", "vendor"), ("vendor", "provider"), ("provider", "vendor"), ("express-order", "order"),
    }
    published = publish("market-jsonld")

    def export(version, syntax, revision=None):
        body = {"op": "ontologyExport", **{**scope, "version": version}, "format": syntax}
        if revision is not None:
            body["revision"] = revision
        return request(body)

    rdf = export("v1", "nquads-v1", published)["document"]
    assert f"<{MODEL}>" in rdf and f"<{SHAPES}>" in rdf
    assert '"2026-02-13T10:01:02.123456789Z"^^' in rdf and '"Fournisseur d’équipement"@fr' in rdf
    assert "_:supplier-count" in rdf and "<urn:input:business-model>" in rdf
    imported = draft("market-nquads", "v2", rdf.replace("é", r"\u00E9").replace("’", r"\U00002019"), "nquads-v1")
    assert imported == preview
    publish("market-nquads")
    exported = export("v1", "jsonld-expanded-v1")["document"]
    assert export("v2", "jsonld-expanded-v1")["document"] == exported
    assert {node["@id"] for node in exported} == {MODEL, SHAPES}
    rebound_supplier = rdf.replace(f"<{BASE}supplier>", "<urn:unrelated:supplier>")
    conflict = draft("rebound-supplier", "v-unused", rebound_supplier, "nquads-v1")
    assert conflict["supported"] is False and "stable ID or IRI conflicts" in conflict["diagnostic"]
    rejected = write("ontologyValidate", 409, tenant="A", draft="rebound-supplier")
    assert rejected["outcome"] == "rejected: ontology catalog conflict"

    schema = {"tenant": "A", "draft": "market-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    normal = request({"op": "ontologySchemaPreview", **schema})
    adoption = write("ontologySchemaApply", **schema, base=normal["base"])["schemaRevision"]
    table_order = normal["classes"]["order"]["relation"]
    table_supplier = normal["classes"]["supplier"]["relation"]
    order_properties = {prop["id"]: prop["field"] for prop in normal["classes"]["order"]["properties"]}
    amount = order_properties["order-total"]
    write("secIdentity", subject="market-reviewer", value={"tenant": "A", "roles": ["market-reviewer"]})
    reviewer = token("market-reviewer")
    for action in ("read", "history", "write"):
        write("secPolicy", key=f"interchange-root-{action}", value={
            "effect": "allow", "action": action, "role": "security-admin", "table": "*", "columns": "*",
        })
    for action in ("read", "history"):
        write("secPolicy", key=f"interchange-reviewer-{action}", value={
            "effect": "allow", "action": action, "role": "market-reviewer", "table": "*", "columns": "*",
        })

    def set_(table, key, value):
        return {"op": "set", "table": table, "key": key, "from": 0, "value": {"tenant": "A", **value}}

    def validate(*, at=15, revision=None, facts="asserted", actor=root, status=200):
        body = {"op": "ontologyValidateSnapshot", **scope, "at": at, "facts": facts}
        if revision is not None:
            body["revision"] = revision
        return request(body, status, actor)

    baseline = write("secWrite", changes=[
        set_(table_order, "order-1", {amount: {"$raftdb.scalar/v1": {"type": "decimal", "value": "1.20"}}}),
        set_(table_supplier, "supplier-a", {}), set_(table_supplier, "supplier-b", {}),
    ])["revision"]
    report = validate(revision=baseline)
    assert report["conforms"] is False
    assert [issue["component"] for issue in report["results"]] == [SH + "MinCountConstraintComponent"]
    assert report["checked"] == 1 and report["publicationRevision"] == published and report["schemaRevision"] == adoption
    assert report["facts"] == "asserted" and report["at"] == 15 and report["revision"] == baseline

    supply = {**scope, "predicate": "supplied-by", "subject": "order-1", "source": "urn:delivery:asserted"}
    one = write("ontologyAssert", **supply, assertion="first-supplier", object="supplier-a", **{"from": 0})["revision"]
    assert validate(revision=one)["conforms"] is True
    assertion_export = {"op": "ontologyAssertions", **scope, "predicate": "supplied-by",
                        "entity": "order-1", "direction": "outgoing", "at": 15, "revision": one,
                        "format": "jsonld-expanded-v1"}
    write("secPolicy", key="interchange-assertion-export", value={
        "effect": "allow", "action": "export", "role": "security-admin", "table": "*", "columns": "*",
    })
    document = request(assertion_export)["document"]
    vocabulary = "urn:raftdb:vocab:"
    slice_ = next(node for node in document[0]["@graph"] if node["@id"] != "_:export")
    slice_[vocabulary + "assertion"][0]["@value"] = "violates-shape"
    slice_[vocabulary + "object"][0]["@value"] = "supplier-b"
    raw = json.dumps(document, separators=(",", ":")).encode("utf-8")
    chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
    import_draft = {"tenant": "A", "draft": "assertion-shape-check"}
    write("ontologyAssertionImportDraft", **{**scope, **import_draft}, format="jsonld-expanded-v1",
          base=one, parts=len(chunks))
    for index, chunk in enumerate(chunks):
        write("ontologyAssertionImportPart", **import_draft, index=index, hex=chunk)
    rejected = write("ontologyAssertionImportApply", 409, **import_draft)
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert validate()["conforms"] is True
    inverse = request({"op": "ontologyInferences", **scope, "predicate": "supplies", "entity": "supplier-a",
                       "direction": "outgoing", "at": 15, "revision": one})
    assert inverse["rows"][0]["values"]["object"] == "order-1"
    assert validate(revision=one, facts="entailed")["conforms"] is True
    reverse = {**scope, "predicate": "supplies", "subject": "supplier-b", "object": "order-1",
               "assertion": "inverse-only", "source": "urn:delivery:inverse", "from": 10, "to": 20}
    inferred = write("ontologyAssert", **reverse)["revision"]
    assert validate(revision=inferred, facts="asserted")["conforms"] is True
    entailed = validate(revision=inferred, facts="entailed")
    assert entailed["conforms"] is False
    assert [issue["component"] for issue in entailed["results"]] == [SH + "MaxCountConstraintComponent"]
    write("ontologyRetract", **reverse)
    both = write("ontologyAssert", **supply, assertion="second-supplier", object="supplier-b", **{"from": 10, "to": 20})["revision"]
    report = validate(at=10, revision=both)
    assert [issue["component"] for issue in report["results"]] == [SH + "MaxCountConstraintComponent"]
    assert report["results"][0]["observed"] == 2 and report["results"][0]["shape"] == shape["id"]
    assert validate(at=20, revision=both)["conforms"] is True
    assert validate(revision=one)["conforms"] is True
    assert validate(revision=both, actor=reviewer)["conforms"] is False
    express = normal["classes"]["express-order"]["relation"]
    inherited = write("secWrite", changes=[set_(express, "express-only", {})])["revision"]
    report = validate(at=20, revision=inherited)
    assert report["checked"] == 2 and len(report["results"]) == 1
    assert report["results"][0]["focus"] == "express-only"
    assert report["results"][0]["component"] == SH + "MinCountConstraintComponent"

    # A caller with only a partial graph must never get a false "exactly one".
    write("secPolicy", key="interchange-hide-supplier", value={
        "effect": "deny", "action": "read", "role": "market-reviewer", "table": "OntologyEndpointKeys",
        "columns": ["entityKey"], "where": {"field": "entityKey", "equals": "supplier-b"},
    })
    assert validate(revision=both, actor=reviewer, status=403)
    print("PASS: named RDF graphs, JSON-LD and N-Quads round trip, OWL inverse and equivalence, "
          "authorized exactly-one SHACL checks at pinned bitemporal snapshots")

    from ontology_graph_write_tests import verify_graph_write
    verify_graph_write(request, write, scope, adoption, inherited, table_order, table_supplier, amount,
                       order_properties["note"], reviewer, api, token, leader, until, call, start, stop)
