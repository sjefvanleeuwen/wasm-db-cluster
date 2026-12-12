"""Verify offline RDF and JSON-LD model round trips through authenticated Raft."""

import json


RDF = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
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

    def draft(name, version, document, syntax="jsonld-expanded-v1", *, catalog=scope["catalog"]):
        encoded = (json.dumps(document, ensure_ascii=False, separators=(",", ":"))
                   if isinstance(document, list) else document).encode("utf-8")
        chunks = [encoded[i:i+96].hex() for i in range(0, len(encoded), 96)]
        write("ontologyDraft", tenant="A", catalog=catalog, version=version, draft=name,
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
    assert report["results"][0]["severity"] == SH + "Violation"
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
    assert entailed["results"][0]["severity"] == SH + "Violation"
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
    verify_qualified_counts(request, write, draft, publish)
    verify_qualified_disjoint(request, write, draft, publish)
    verify_subject_targets(request, write, draft, publish)
    verify_object_targets(request, write, draft, publish)
    verify_target_nodes(request, write, draft, publish)
    verify_has_value(request, write, draft, publish)
    verify_disjoint(request, write, draft, publish)
    verify_equals(request, write, draft, publish)
    verify_numeric_bounds(request, write, draft, publish)
    verify_property_has_value(request, write, draft, publish)
    verify_datatype_in(request, write, draft, publish)
    verify_datatype_equals(request, write, draft, publish)
    verify_datatype_less_than(request, write, draft, publish)
    verify_string_lengths(request, write, draft, publish)
    verify_string_patterns(request, write, draft, publish)
    verify_in_constraint(request, write, draft, publish)
    verify_logical_or(request, write, draft, publish)
    verify_logical_or_only(request, write, draft, publish)
    verify_logical_and(request, write, draft, publish)
    verify_logical_not(request, write, draft, publish)
    verify_closed_shapes(request, write, draft, publish)


def qualified_fixture():
    types = ("order", "supplier", "certified", "preferred")
    named_types = [{"@id": BASE + name, "@type": [OWL + "Class"]} for name in types]
    named_types[-1][RDFS + "subClassOf"] = [ref(BASE + "certified")]
    named_types[-2][RDFS + "subClassOf"] = [ref(BASE + "supplier")]
    return [
        {"@id": MODEL, "@graph": [
            *named_types,
            {"@id": BASE + "supplied-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")],
             OWL + "inverseOf": [ref(BASE + "supplies")]},
            {"@id": BASE + "supplies", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "supplier")], RDFS + "range": [ref(BASE + "order")]},
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "certified-source-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:certified-source-count")]},
            {"@id": "_:certified-source-count", SH + "path": [ref(BASE + "supplied-by")],
             SH + "qualifiedValueShape": [ref("_:certified-type")],
             SH + "qualifiedMinCount": [literal("1", XSD + "integer")],
             SH + "qualifiedMaxCount": [literal("1", XSD + "integer")]},
            {"@id": "_:certified-type", "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "certified")]},
        ]},
    ]


def verify_qualified_counts(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "qualified", "version": "v1"}
    model = qualified_fixture()
    missing = qualified_fixture()
    missing[1]["@graph"][2].pop(SH + "class")
    unsupported = draft("qualified-no-class", "bad-class", missing, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "requires one named class" in unsupported["diagnostic"]
    rehomed = qualified_fixture()
    rehomed[0]["@graph"].append(rehomed[1]["@graph"].pop())
    unsupported = draft("qualified-cross-graph", "bad-graph", rehomed, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "shape graph" in unsupported["diagnostic"]

    preview = draft("qualified-model", "v1", model, catalog=scope["catalog"])
    shape, = preview["shapes"]
    assert (shape["qualifiedClass"], shape["qualifiedValueShape"], shape["qualifiedMinCount"],
            shape["qualifiedMaxCount"], shape["graph"]) == ("certified", "_:certified-type", 1, 1, SHAPES)
    publication = publish("qualified-model")
    export = {"op": "ontologyExport", **scope, "format": "nquads-v1", "revision": publication}
    nquads = request(export)["document"]
    assert f"<{SH}qualifiedValueShape> _:certified-type <{SHAPES}>" in nquads
    assert draft("qualified-nquads", "v2", nquads, "nquads-v1", catalog=scope["catalog"]) == preview
    publish("qualified-nquads")
    jsonld = {"op": "ontologyExport", **scope, "format": "jsonld-expanded-v1"}
    assert request(jsonld)["document"] == request({**jsonld, "version": "v2"})["document"]

    adoption = {"tenant": "A", "draft": "qualified-schema"}
    write("ontologySchemaDraft", **{**scope, **adoption}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **adoption})
    adopted = write("ontologySchemaApply", **adoption, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]

    def instance(class_id, key, start=0, stop=None):
        return {"op": "set", "table": classes[class_id]["relation"], "key": key, "from": start,
                "value": {"tenant": "A"}, **({"to": stop} if stop is not None else {})}

    def named(id_, subject, object_, predicate="supplied-by", start=0, stop=None):
        return write("ontologyAssert", **scope, assertion=id_, subject=subject, object=object_,
                     predicate=predicate, source="urn:qualified:test",
                     **{"from": start, **({"to": stop} if stop is not None else {})})["revision"]

    def report(revision, at, facts="asserted"):
        result = request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": facts})
        assert result["at"] == at and result["revision"] == revision and result["facts"] == facts
        assert result["checked"] == 1 and result["publicationRevision"] == publication and result["schemaRevision"] == adopted
        return result

    def fails(result, bound, observed):
        issue, = result["results"]
        assert not result["conforms"]
        assert issue == {"shape": shape["id"], "shapeIri": shape["shapeIri"], "focus": "order",
                         "predicate": "supplied-by", "component": SH + f"Qualified{bound}CountConstraintComponent",
                         "severity": SH + "Violation", "observed": observed, "qualifiedClass": "certified", f"qualified{bound}Count": 1}

    write("secWrite", changes=[instance("order", "order"), *(instance("supplier", s) for s in ("a", "b", "c"))])
    named("q-a", "order", "a")
    named("q-a-alias", "order", "a")
    before_certification = named("q-b", "order", "b")
    fails(report(before_certification, 15), "Min", 0)
    certified = write("secWrite", changes=[instance("preferred", "a", 10, 20)])["revision"]
    assert report(certified, 10)["conforms"] and report(certified, 15)["conforms"]
    fails(report(certified, 20), "Min", 0)
    write("secWrite", changes=[instance("certified", "c", 11, 14)])
    inverse = named("q-c-inverse", "c", "order", "supplies", 11, 14)
    assert report(inverse, 12)["conforms"]
    fails(report(inverse, 12, "entailed"), "Max", 2)
    assert report(inverse, 14, "entailed")["conforms"]

    # Adding a qualifying class to an existing value can break the bound
    # without editing any of the subject's assertions.
    graph = {**scope, "schemaRevision": adopted, "dataRevision": inverse, "from": 14, "to": 15}
    failed = write("ontologyGraphWrite", 409, **graph, edits=[["create", "certified", "b", {}]])
    assert failed["outcome"] == "rejected: ontology graph constraint"
    assert report(failed["revision"], 14)["conforms"]
    qualified_table = classes["certified"]["relation"]
    assert request({"op": "query", "at": 14, "plan": {"op": "scan", "table": qualified_table, "key": "b"}})["rows"] == []
    failed_removal = write("ontologyGraphWrite", 409, **graph, source="urn:qualified:withdrawn", edits=[
        ["disconnect", "supplied-by", "q-a", "order", "a"],
        ["disconnect", "supplied-by", "q-a-alias", "order", "a"],
    ])
    assert failed_removal["outcome"] == "rejected: ontology graph constraint"
    assert report(failed_removal["revision"], 14)["conforms"]

    over = write("secWrite", changes=[instance("certified", "b", 15, 18)])["revision"]
    fails(report(over, 15), "Max", 2)
    assert report(over, 18)["conforms"] and report(certified, 15)["conforms"]
    print("PASS: class-qualified SHACL bounds, canonical JSON-LD/N-Quads round trips, asserted and entailed "
          "bitemporal counts, distinct values and staged classification/edge rollback")


def qualified_disjoint_fixture():
    model = qualified_fixture()
    owner = model[1]["@graph"][0]
    owner[SH + "property"].append(ref("_:preferred-source-count"))
    owner2 = {"@id": BASE + "preferred-source-shape", "@type": [SH + "NodeShape"],
              SH + "targetClass": [ref(BASE + "order")],
              SH + "property": [ref("_:certified-source-count"), ref("_:preferred-review-count")]}
    model[1]["@graph"].extend([
        owner2,
        {"@id": "_:preferred-source-count", SH + "path": [ref(BASE + "supplied-by")],
         SH + "qualifiedValueShape": [ref("_:preferred-type")],
         SH + "qualifiedMinCount": [literal("1", XSD + "integer")]},
        {"@id": "_:preferred-review-count", SH + "path": [ref(BASE + "supplied-by")],
         SH + "qualifiedValueShape": [ref("_:preferred-review-type")],
         SH + "qualifiedMinCount": [literal("1", XSD + "integer")]},
        {"@id": "_:preferred-type", "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "preferred")]},
        {"@id": "_:preferred-review-type", "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "preferred")]},
    ])
    model[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("true", XSD + "boolean")]
    return model


def verify_qualified_disjoint(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "qualified-disjoint", "version": "v1"}
    model = qualified_disjoint_fixture()
    preview = draft("qualified-disjoint-model", "v1", model, catalog=scope["catalog"])
    by_shape = {item["propertyShape"]: item for item in preview["shapes"]}
    qualified = by_shape["_:certified-source-count"]
    assert qualified["qualifiedValueShapesDisjoint"] is True
    assert qualified["qualifiedDisjointClasses"] == ["preferred"]
    assert by_shape["_:preferred-source-count"]["qualifiedClass"] == "preferred"

    whitespace_boolean = qualified_disjoint_fixture()
    whitespace_boolean[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal(" \ttrue\r\n", XSD + "boolean")]
    whitespace_preview = draft("qualified-disjoint-boolean-whitespace", "whitespace", whitespace_boolean,
                               catalog=scope["catalog"])
    whitespace_shape = {item["propertyShape"]: item for item in whitespace_preview["shapes"]}["_:certified-source-count"]
    assert whitespace_shape["qualifiedValueShapesDisjoint"] is True

    invalid_type = qualified_disjoint_fixture()
    invalid_type[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("true", XSD + "string")]
    rejected = draft("qualified-disjoint-type", "invalid-type", invalid_type, catalog=scope["catalog"])
    assert rejected["supported"] is False and "xsd:boolean" in rejected["diagnostic"]
    invalid_lexical = qualified_disjoint_fixture()
    invalid_lexical[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("yes", XSD + "boolean")]
    rejected = draft("qualified-disjoint-lexical", "invalid-lexical", invalid_lexical, catalog=scope["catalog"])
    assert rejected["supported"] is False and "xsd:boolean" in rejected["diagnostic"]
    duplicate = qualified_disjoint_fixture()
    duplicate[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"].append(literal("false", XSD + "boolean"))
    rejected = draft("qualified-disjoint-duplicate", "duplicate", duplicate, catalog=scope["catalog"])
    assert rejected["supported"] is False and "occur once" in rejected["diagnostic"]
    unbound = qualified_disjoint_fixture()
    unbound[1]["@graph"][1].pop(SH + "qualifiedValueShape")
    unbound[1]["@graph"][1].pop(SH + "qualifiedMinCount")
    unbound[1]["@graph"][1].pop(SH + "qualifiedMaxCount")
    unbound[1]["@graph"] = [item for item in unbound[1]["@graph"]
                             if item.get("@id") != "_:certified-type"]
    unbound[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("true", XSD + "boolean")]
    rejected = draft("qualified-disjoint-unbound", "unbound", unbound, catalog=scope["catalog"])
    assert rejected["supported"] is False and "qualified" in rejected["diagnostic"].lower(), rejected
    cross_graph = qualified_disjoint_fixture()
    flag = cross_graph[1]["@graph"][1].pop(SH + "qualifiedValueShapesDisjoint")
    cross_graph[0]["@graph"].append({"@id": "_:certified-source-count", SH + "qualifiedValueShapesDisjoint": flag})
    rejected = draft("qualified-disjoint-cross-graph", "cross-graph", cross_graph, catalog=scope["catalog"])
    assert rejected["supported"] is False and "shape graph" in rejected["diagnostic"]
    untargeted_parent = qualified_disjoint_fixture()
    untargeted_parent[1]["@graph"][3].pop(SH + "targetClass")
    untargeted_parent[1]["@graph"][3].pop("@type")
    rejected = draft("qualified-disjoint-untargeted-parent", "untargeted-parent", untargeted_parent,
                     catalog=scope["catalog"])
    assert rejected["supported"] is False and "sibling parent" in rejected["diagnostic"]
    nested_sibling = qualified_disjoint_fixture()
    preferred_type = next(item for item in nested_sibling[1]["@graph"] if item.get("@id") == "_:preferred-type")
    preferred_type[SH + "property"] = [ref("_:nested-preferred-property")]
    rejected = draft("qualified-disjoint-nested-sibling", "nested-sibling", nested_sibling,
                     catalog=scope["catalog"])
    assert rejected["supported"] is False and "only one named class" in rejected["diagnostic"]
    nested_qualifier = qualified_disjoint_fixture()
    certified_type = next(item for item in nested_qualifier[1]["@graph"]
                          if item.get("@id") == "_:certified-type")
    certified_type[SH + "targetClass"] = [ref(BASE + "order")]
    certified_type[SH + "property"] = [ref("_:certified-source-count"), ref("_:preferred-source-count")]
    rejected = draft("qualified-disjoint-nested-qualifier", "nested-qualifier", nested_qualifier,
                     catalog=scope["catalog"])
    assert rejected["supported"] is False
    over_limit = qualified_fixture()
    owner = over_limit[1]["@graph"][0]
    over_limit[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("true", XSD + "boolean")]
    for index in range(17):
        property_shape = f"_:qualified-sibling-{index}"
        value_shape = f"_:qualified-sibling-type-{index}"
        owner[SH + "property"].append(ref(property_shape))
        over_limit[1]["@graph"].extend([
            {"@id": property_shape, SH + "path": [ref(BASE + "supplied-by")],
             SH + "qualifiedValueShape": [ref(value_shape)],
             SH + "qualifiedMinCount": [literal("1", XSD + "integer")]},
            {"@id": value_shape, "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "preferred")]},
        ])
    rejected = draft("qualified-disjoint-limit", "over-limit", over_limit, catalog=scope["catalog"])
    assert rejected["supported"] is False and "sibling shape limit" in rejected["diagnostic"]
    false_value = qualified_fixture()
    false_value[1]["@graph"][1][SH + "qualifiedValueShapesDisjoint"] = [literal("false", XSD + "boolean")]
    false_preview = draft("qualified-disjoint-false", "false-value", false_value, catalog=scope["catalog"])
    false_shape, = false_preview["shapes"]
    assert "qualifiedValueShapesDisjoint" not in false_shape

    publication = publish("qualified-disjoint-model")
    export = {"op": "ontologyExport", **scope, "format": "nquads-v1", "revision": publication}
    nquads = request(export)["document"]
    assert f'<{SH}qualifiedValueShapesDisjoint> "true"^^<{XSD}boolean>' in nquads
    roundtrip = draft("qualified-disjoint-nquads", "v2", nquads, "nquads-v1", catalog=scope["catalog"])
    assert roundtrip == preview
    publish("qualified-disjoint-nquads")
    jsonld = {"op": "ontologyExport", **scope, "format": "jsonld-expanded-v1"}
    document = request(jsonld)["document"]
    assert request({**jsonld, "version": "v2"})["document"] == document
    assert draft("qualified-disjoint-jsonld", "v3", document, "jsonld-expanded-v1", catalog=scope["catalog"]) == preview

    adoption = {"tenant": "A", "draft": "qualified-disjoint-schema"}
    write("ontologySchemaDraft", **{**scope, **adoption}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **adoption})
    adopted = write("ontologySchemaApply", **adoption, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]

    def instance(class_id, key, start=0, stop=None):
        return {"op": "set", "table": classes[class_id]["relation"], "key": key, "from": start,
                "value": {"tenant": "A"}, **({"to": stop} if stop is not None else {})}

    def named(id_, subject, object_, start=0, stop=None):
        return write("ontologyAssert", **scope, assertion=id_, subject=subject, object=object_,
                     predicate="supplied-by", source="urn:qualified-disjoint:test",
                     **{"from": start, **({"to": stop} if stop is not None else {})})["revision"]

    def report(revision, at, facts="asserted"):
        result = request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": facts})
        assert result["at"] == at and result["revision"] == revision and result["facts"] == facts
        assert result["publicationRevision"] == publication and result["schemaRevision"] == adopted
        return result

    write("secWrite", changes=[instance("order", "order"), *(instance("supplier", s) for s in ("a", "b", "c"))])
    write("secWrite", changes=[instance("preferred", "a")])
    write("secWrite", changes=[instance("certified", "b")])
    named("qd-a", "order", "a")
    revision = named("qd-b", "order", "b")
    assert report(revision, 14)["conforms"]
    assert report(revision, 14, "entailed")["conforms"]

    graph = {**scope, "schemaRevision": adopted, "dataRevision": revision, "from": 15, "to": 20}
    failed = write("ontologyGraphWrite", 409, **graph, edits=[["create", "preferred", "b", {}]])
    assert failed["outcome"] == "rejected: ontology graph constraint"
    assert report(failed["revision"], 15)["conforms"]
    graph_revision = write("ontologyGraphWrite", source="urn:qualified-disjoint:test", **graph, edits=[
        ["create", "preferred", "b", {}], ["create", "certified", "c", {}],
        ["connect", "supplied-by", "qd-c", "order", "c"],
    ])["revision"]
    assert report(graph_revision, 14)["conforms"]
    assert report(graph_revision, 15)["conforms"]
    assert report(graph_revision, 15, "entailed")["conforms"]
    assert report(graph_revision, 20)["conforms"]
    print("PASS: SHACL qualified sibling exclusion across shared parent shapes, subclass closure, RDF round trip, "
          "asserted/entailed snapshots and atomic temporal classification/edge writes")


def subject_target_fixture():
    def relationship(id_, domain, range_, inverse=None):
        return {"@id": BASE + id_, "@type": [OWL + "ObjectProperty"],
                RDFS + "domain": [ref(BASE + domain)], RDFS + "range": [ref(BASE + range_)],
                **({OWL + "inverseOf": [ref(BASE + inverse)]} if inverse else {})}

    return [
        {"@id": MODEL, "@graph": [
            *({"@id": BASE + name, "@type": [OWL + "Class"]} for name in ("order", "review", "approver")),
            relationship("needs-review", "order", "review", "review-of"),
            relationship("review-of", "review", "order"),
            relationship("approved-by", "order", "approver"),
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "approval-shape", "@type": [SH + "NodeShape"],
             SH + "targetSubjectsOf": [ref(BASE + "needs-review")], SH + "property": [ref("_:approval")]},
            {"@id": "_:approval", SH + "path": [ref(BASE + "approved-by")],
             SH + "minCount": [literal("1", XSD + "integer")]},
        ]},
    ]


def verify_subject_targets(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "approval", "version": "v1"}
    invalid_severity = subject_target_fixture()
    invalid_severity[1]["@graph"][1][SH + "severity"] = [ref(BASE + "Critical")]
    unsupported = draft("approval-severity-invalid", "bad-severity-invalid", invalid_severity,
                        catalog=scope["catalog"])
    assert unsupported["supported"] is False and "supports only" in unsupported["diagnostic"]
    repeated_severity = subject_target_fixture()
    repeated_severity[1]["@graph"][1][SH + "severity"] = [ref(SH + "Info"), ref(SH + "Warning")]
    unsupported = draft("approval-severity-repeated", "bad-severity-repeated", repeated_severity,
                        catalog=scope["catalog"])
    assert unsupported["supported"] is False and "single IRI" in unsupported["diagnostic"]
    node_severity = subject_target_fixture()
    node_severity[1]["@graph"][0][SH + "severity"] = [ref(SH + "Warning")]
    unsupported = draft("approval-node-severity", "bad-node-severity", node_severity,
                        catalog=scope["catalog"])
    assert unsupported["supported"] is False and "NodeShape" in unsupported["diagnostic"]
    message_model = subject_target_fixture()
    message_model[1]["@graph"][1][SH + "severity"] = [ref(SH + "Warning")]
    message_model[1]["@graph"][1][SH + "message"] = [
        literal("Approver required", XSD + "string"), {"@value": "An approver is required", "@language": "EN"}]
    bad_location = subject_target_fixture()
    bad_location[1]["@graph"][0][SH + "message"] = [literal("Choose an approver", XSD + "string")]
    unsupported = draft("approval-node-message", "bad-node-message", bad_location, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "NodeShape" in unsupported["diagnostic"]
    bad_datatype = subject_target_fixture()
    bad_datatype[1]["@graph"][1][SH + "message"] = [literal("12", XSD + "integer")]
    unsupported = draft("approval-message-type", "bad-message-type", bad_datatype, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "xsd:string" in unsupported["diagnostic"]
    duplicate_language = subject_target_fixture()
    duplicate_language[1]["@graph"][1][SH + "message"] = [
        {"@value": "One", "@language": "en"}, {"@value": "Two", "@language": "EN"}]
    unsupported = draft("approval-message-language", "bad-message-language", duplicate_language,
                        catalog=scope["catalog"])
    assert unsupported["supported"] is False and "Duplicate SHACL message language tag" in unsupported["diagnostic"]
    too_long = subject_target_fixture()
    too_long[1]["@graph"][1][SH + "message"] = [literal("x" * 513, XSD + "string")]
    unsupported = draft("approval-message-limit", "bad-message-limit", too_long, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "512 UTF-8 bytes" in unsupported["diagnostic"]
    too_many = subject_target_fixture()
    too_many[1]["@graph"][1][SH + "message"] = [literal(f"Message {index}", XSD + "string")
                                                   for index in range(9)]
    unsupported = draft("approval-message-count", "bad-message-count", too_many, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "SHACL message limit" in unsupported["diagnostic"]
    mixed = subject_target_fixture()
    mixed[1]["@graph"][0][SH + "targetClass"] = [ref(BASE + "order")]
    unsupported = draft("approval-mixed", "bad-mixed", mixed, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "one target selector" in unsupported["diagnostic"]
    wrong_domain = subject_target_fixture()
    wrong_domain[1]["@graph"][1][SH + "path"] = [ref(BASE + "review-of")]
    unsupported = draft("approval-domain", "bad-domain", wrong_domain, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "share the declared source class" in unsupported["diagnostic"]
    unconstrained = subject_target_fixture()
    unconstrained[1]["@graph"][1].pop(SH + "minCount")
    unsupported = draft("approval-no-count", "bad-count", unconstrained, catalog=scope["catalog"])
    assert unsupported["supported"] is False and "relationship constraints" in unsupported["diagnostic"]

    preview = draft("approval-subjects", "v1", message_model, catalog=scope["catalog"])
    shape, = preview["shapes"]
    assert (shape["targetPredicate"], shape["class"], shape["predicate"], shape["graph"]) == (
        "needs-review", "order", "approved-by", SHAPES)
    assert shape["severity"] == SH + "Warning"
    assert {(message["text"], message["language"]) for message in shape["messages"]} == {
        ("Approver required", None), ("An approver is required", "en")}
    published = publish("approval-subjects")
    rdf = request({"op": "ontologyExport", **scope, "format": "nquads-v1", "revision": published})["document"]
    assert f"<{SH}targetSubjectsOf> <{BASE}needs-review> <{SHAPES}>" in rdf
    assert draft("approval-reimport", "v2", rdf, "nquads-v1", catalog=scope["catalog"]) == preview
    publish("approval-reimport")
    jsonld = {"op": "ontologyExport", **scope, "format": "jsonld-expanded-v1"}
    assert request(jsonld)["document"] == request({**jsonld, "version": "v2"})["document"]

    schema = {"tenant": "A", "draft": "approval-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    adoption = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    baseline = write("secWrite", changes=[
        {"op": "set", "table": classes[class_id]["relation"], "key": key, "from": 0, "value": {"tenant": "A"}}
        for class_id, key in (("order", "flagged"), ("order", "ordinary"), ("review", "review"),
                              ("approver", "approver"))
    ])["revision"]

    def report(revision, at, facts="asserted"):
        result = request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": facts})
        assert (result["revision"], result["at"], result["facts"]) == (revision, at, facts)
        assert (result["publicationRevision"], result["schemaRevision"]) == (published, adoption)
        return result

    def failure(result, subject, checked=1):
        assert result["conforms"] is False and result["checked"] == checked
        issue, = result["results"]
        assert issue == {"shape": shape["id"], "shapeIri": shape["shapeIri"], "focus": subject,
                         "predicate": "approved-by", "targetPredicate": "needs-review",
                         "component": SH + "MinCountConstraintComponent", "severity": SH + "Warning",
                         "observed": 0, "minCount": 1, "messages": shape["messages"]}

    def named(id_, predicate, subject, object_, start, stop):
        return write("ontologyAssert", **scope, assertion=id_, predicate=predicate, subject=subject, object=object_,
                     source="urn:approval:test", **{"from": start, "to": stop})["revision"]

    assert report(baseline, 10)["checked"] == 0
    flag = named("open-review", "needs-review", "flagged", "review", 10, 20)
    alias = named("review-alias", "needs-review", "flagged", "review", 11, 15)
    assert report(flag, 9)["checked"] == 0 and report(flag, 20)["checked"] == 0
    failure(report(flag, 10), "flagged")
    failure(report(alias, 12), "flagged")
    approve = named("approve-review", "approved-by", "flagged", "approver", 12, 16)
    assert report(approve, 12)["conforms"] and report(approve, 12)["checked"] == 1
    failure(report(approve, 16), "flagged")
    reverse = named("reverse-review", "review-of", "review", "ordinary", 14, 18)
    assert report(reverse, 14)["conforms"] and report(reverse, 14)["checked"] == 1
    failure(report(reverse, 14, "entailed"), "ordinary", 2)

    graph = {**scope, "schemaRevision": adoption, "dataRevision": reverse, "from": 12, "to": 14,
             "source": "urn:approval:atomic"}
    activate = ["connect", "needs-review", "new-review", "ordinary", "review"]
    for line_break in ("\n", "\r"):
        dot_rejected = write("ontologyGraphWrite", 409, **graph,
                             edits=[["correct", "order", "pattern-order-1",
                                     {"note": "AB-12", "symbol": line_break}]])
        assert dot_rejected["outcome"] == "rejected: ontology graph constraint"
        assert report(dot_rejected["revision"], 15)["conforms"]

    rejected = write("ontologyGraphWrite", 409, **graph, edits=[activate])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 13)["checked"] == 1
    approved_together = write("ontologyGraphWrite", **graph, edits=[
        activate, ["connect", "approved-by", "new-review-approval", "ordinary", "approver"],
    ])["revision"]
    assert report(approved_together, 13)["checked"] == 2 and report(approved_together, 13)["conforms"]

    def assertion_import(name, export, base, status=200):
        document = request(export)["document"].encode("utf-8")
        parts = [document[offset:offset+96].hex() for offset in range(0, len(document), 96)]
        import_draft = {"tenant": "A", "draft": name}
        write("ontologyAssertionImportDraft", **{**scope, **import_draft}, format="nquads-v1",
              base=base, parts=len(parts))
        for index, chunk in enumerate(parts):
            write("ontologyAssertionImportPart", **import_draft, index=index, hex=chunk)
        return write("ontologyAssertionImportApply", status, **import_draft)

    # A trusted assertion import validates its target over the whole half-open interval.
    export = {"op": "ontologyAssertions", **scope, "predicate": "needs-review",
              "entity": "flagged", "direction": "outgoing", "at": 10, "revision": flag, "format": "nquads-v1"}
    blocked_import = assertion_import("approval-blocked-import", export, approved_together, 409)
    assert blocked_import["outcome"] == "rejected: ontology graph constraint"
    current = request({field: value for field, value in export.items() if field not in ("format", "revision")})
    assert current["rows"][0]["values"]["recordingRevision"] == flag
    valid_export = {field: value for field, value in export.items() if field != "at"}
    valid_export.update({"entity": "ordinary", "revision": approved_together, "from": 12, "to": 14})
    imported = assertion_import("approval-valid-import", valid_export, approved_together)["importRevision"]
    assert report(imported, 11)["checked"] == 1
    assert report(imported, 12)["checked"] == 2 and report(imported, 12)["conforms"]
    assert report(imported, 14)["checked"] == 1 and report(imported, 14)["conforms"]

    # The last target edge can be retracted in a later knowledge revision.
    closed = write("ontologyGraphWrite", **{**graph, "dataRevision": imported, "from": 16, "to": 20},
                   edits=[["disconnect", "needs-review", "open-review", "flagged", "review"]])["revision"]
    assert report(closed, 16)["conforms"] and report(closed, 16)["checked"] == 0
    failure(report(approved_together, 16), "flagged")
    print("PASS: SHACL subjects-of targets, RDF profile round trips, asserted and entailed temporal focus, "
          "alias deduplication, and atomic target activation, removal and import rollback")


def object_target_fixture():
    model = subject_target_fixture()
    node = model[1]["@graph"][0]
    del node[SH + "targetSubjectsOf"]
    node[SH + "targetObjectsOf"] = [ref(BASE + "review-of")]
    return model


def verify_object_targets(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "reviewed-orders", "version": "v1"}
    wrong_range = object_target_fixture()
    wrong_range[1]["@graph"][0][SH + "targetObjectsOf"] = [ref(BASE + "needs-review")]
    invalid = draft("order-review-range", "bad-range", wrong_range, catalog=scope["catalog"])
    assert not invalid["supported"] and "object target range" in invalid["diagnostic"]
    mixed = object_target_fixture()
    mixed[1]["@graph"][0][SH + "targetSubjectsOf"] = [ref(BASE + "needs-review")]
    invalid = draft("order-review-mixed", "bad-mixed", mixed, catalog=scope["catalog"])
    assert not invalid["supported"] and "one target selector" in invalid["diagnostic"]

    preview = draft("order-review-objects", "v1", object_target_fixture(), catalog=scope["catalog"])
    shape, = preview["shapes"]
    assert (shape["targetPredicate"], shape["targetEndpoint"], shape["class"], shape["predicate"]) == (
        "review-of", "object", "order", "approved-by")
    assert shape["severity"] == SH + "Violation"
    published = publish("order-review-objects")
    spec_export = {"op": "ontologyExport", **scope, "format": "nquads-v1", "revision": published}
    nquads = request(spec_export)["document"]
    assert f"<{SH}targetObjectsOf> <{BASE}review-of> <{SHAPES}>" in nquads
    assert draft("order-review-reimport", "v2", nquads, "nquads-v1", catalog=scope["catalog"]) == preview
    publish("order-review-reimport")
    jsonld = {"op": "ontologyExport", **scope, "format": "jsonld-expanded-v1"}
    assert request(jsonld)["document"] == request({**jsonld, "version": "v2"})["document"]

    schema = {"tenant": "A", "draft": "order-review-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    adoption = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]

    def instances(class_id, *keys):
        return [{"op": "set", "table": classes[class_id]["relation"], "key": key, "from": 0, "value": {"tenant": "A"}}
                for key in keys]

    write("secWrite", changes=instances("order", "alpha", "beta", "unused"))
    baseline = write("secWrite", changes=instances("review", "source-a", "source-b") +
                     instances("approver", "approver"))["revision"]

    def report(revision, at, facts="asserted"):
        result = request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": facts})
        assert (result["revision"], result["at"], result["facts"]) == (revision, at, facts)
        assert (result["publicationRevision"], result["schemaRevision"]) == (published, adoption)
        return result

    def failure(result, subject, checked=1):
        assert result["conforms"] is False and result["checked"] == checked
        issue, = result["results"]
        assert issue == {"shape": shape["id"], "shapeIri": shape["shapeIri"], "focus": subject,
                         "predicate": "approved-by", "targetPredicate": "review-of", "targetEndpoint": "object",
                         "component": SH + "MinCountConstraintComponent", "severity": SH + "Violation",
                         "observed": 0, "minCount": 1}

    def named(id_, predicate, subject, object_, start, stop):
        return write("ontologyAssert", **scope, assertion=id_, predicate=predicate, subject=subject, object=object_,
                     source="urn:review:object", **{"from": start, "to": stop})["revision"]

    assert report(baseline, 10)["checked"] == 0
    first = named("review-alpha", "review-of", "source-a", "alpha", 10, 20)
    second = named("second-alpha", "review-of", "source-b", "alpha", 11, 18)
    assert report(first, 9)["checked"] == 0 and report(first, 20)["checked"] == 0
    failure(report(first, 10), "alpha")
    failure(report(second, 12), "alpha")
    certified = named("alpha-approved", "approved-by", "alpha", "approver", 12, 16)
    assert report(certified, 12)["conforms"] and report(certified, 12)["checked"] == 1
    failure(report(certified, 16), "alpha")
    inverse = named("beta-reverse", "needs-review", "beta", "source-a", 13, 15)
    assert report(inverse, 13)["conforms"] and report(inverse, 13)["checked"] == 1
    failure(report(inverse, 13, "entailed"), "beta", 2)

    graph = {**scope, "schemaRevision": adoption, "dataRevision": inverse, "from": 13, "to": 14,
             "source": "urn:review:atomic"}
    fresh = write("ontologyGraphWrite", 409, **graph, edits=[
        ["connect", "review-of", "review-unused", "source-b", "unused"],
    ])
    assert fresh["outcome"] == "rejected: ontology graph constraint"
    assert report(fresh["revision"], 13)["checked"] == 1
    retarget = ["connect", "review-of", "review-alpha", "source-a", "beta"]
    rejected = write("ontologyGraphWrite", 409, **graph, edits=[retarget])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 13)["checked"] == 1
    before_retry = {"op": "ontologyAssertions", **scope, "predicate": "review-of", "entity": "source-a",
                    "direction": "outgoing", "at": 13, "revision": rejected["revision"]}
    assert request(before_retry)["rows"][0]["values"]["object"] == "alpha"
    retargeted = write("ontologyGraphWrite", **graph, edits=[
        retarget, ["connect", "approved-by", "approve-beta", "beta", "approver"],
    ])["revision"]
    assert report(retargeted, 13)["conforms"] and report(retargeted, 13)["checked"] == 2
    assert report(retargeted, 14)["conforms"] and report(retargeted, 14)["checked"] == 1

    transfer = {"op": "ontologyAssertions", **scope, "predicate": "review-of", "entity": "source-a",
                "direction": "outgoing", "format": "nquads-v1", "revision": retargeted}

    def import_assertion(name, text, base, expected=200):
        raw = text.encode("utf-8")
        chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
        key = {"tenant": "A", "draft": name}
        write("ontologyAssertionImportDraft", **{**scope, **key}, base=base, format="nquads-v1", parts=len(chunks))
        for index, chunk in enumerate(chunks):
            write("ontologyAssertionImportPart", **key, index=index, hex=chunk)
        return write("ontologyAssertionImportApply", expected, **key)

    older = request({**transfer, "at": 15})["document"]
    assert f'<urn:raftdb:vocab:object> "alpha"' in older
    rejected_import = import_assertion("review-object-rejected", older.replace('"alpha"', '"beta"'), retargeted, 409)
    assert rejected_import["outcome"] == "rejected: ontology graph constraint", {"response": rejected_import, "document": unauthorized_import_document}
    visible = {field: value for field, value in transfer.items() if field not in ("format", "revision")}
    assert request({**visible, "at": 15})["rows"][0]["values"]["object"] == "alpha"
    exported = request({**transfer, "from": 13, "to": 14})["document"]
    installed = import_assertion("review-object-accepted", exported, retargeted)["importRevision"]
    imported, = request({**visible, "at": 13})["rows"]
    assert imported["values"]["object"] == "beta" and imported["values"]["recordingRevision"] == installed
    assert report(installed, 13)["checked"] == 2 and report(installed, 14)["checked"] == 1

    withdrawal = {**graph, "dataRevision": installed, "from": 16, "to": 18}
    disconnect = ["disconnect", "review-of", "review-alpha", "source-a", "alpha"]
    still_targeted = write("ontologyGraphWrite", 409, **withdrawal, edits=[disconnect])
    assert still_targeted["outcome"] == "rejected: ontology graph constraint"
    closed = write("ontologyGraphWrite", **withdrawal, edits=[
        disconnect, ["disconnect", "review-of", "second-alpha", "source-b", "alpha"],
    ])["revision"]
    assert report(closed, 16)["conforms"] and report(closed, 16)["checked"] == 0
    failure(report(closed, 18), "alpha")
    failure(report(installed, 16), "alpha")
    print("PASS: SHACL objects-of targets, RDF round trips, distinct incoming references and inferred focus, "
          "atomic retargeting and import with temporal deactivation")



def has_value_fixture(required=BASE + "mandatory-approver"):
    return [
        {"@id": MODEL, "@graph": [
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "approver", "@type": [OWL + "Class"]},
            {"@id": BASE + "approved-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "approver")]},
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:required-approver")]},
            {"@id": "_:required-approver", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "approved-by")], SH + "hasValue": [ref(required)]},
        ]},
    ]



def target_node_fixture(target=BASE + "flagged"):
    model = subject_target_fixture()
    model[0]["@graph"].append({"@id": BASE + "express-order", "@type": [OWL + "Class"],
                               RDFS + "subClassOf": [ref(BASE + "order")]})
    node = model[1]["@graph"][0]
    del node[SH + "targetSubjectsOf"]
    node[SH + "targetNode"] = [ref(target)]
    return model


def verify_target_nodes(request, write, draft, publish):
    catalog = "approval-target-node"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    target_key = BASE + "flagged"

    def unsupported(name, document, expected=None):
        result = draft(name, "invalid", document, catalog=catalog)
        assert not result["supported"], (name, result)
        if expected:
            assert expected in result["diagnostic"], (name, result)

    blank = target_node_fixture("_:focus")
    unsupported("target-node-blank", blank, "Blank RDF identifiers")
    literal_target = target_node_fixture()
    literal_target[1]["@graph"][0][SH + "targetNode"] = [literal("flagged", XSD + "string")]
    unsupported("target-node-literal", literal_target, "target")
    repeated = target_node_fixture()
    repeated[1]["@graph"][0][SH + "targetNode"].append(ref(BASE + "ordinary"))
    unsupported("target-node-repeated", repeated, "one target selector")
    mixed = target_node_fixture()
    mixed[1]["@graph"][0][SH + "targetClass"] = [ref(BASE + "order")]
    unsupported("target-node-mixed", mixed, "one target selector")
    overlong = target_node_fixture("urn:" + ("x" * 101))
    unsupported("target-node-overlong", overlong, "entity key limit")
    foreign = target_node_fixture()
    target_value = foreign[1]["@graph"][0].pop(SH + "targetNode")
    foreign.append({"@id": BASE + "foreign-targets", "@graph": [
        {"@id": BASE + "approval-shape", SH + "targetNode": target_value}]})
    unsupported("target-node-cross-graph", foreign, "share one graph")
    foreign_property_type = target_node_fixture()
    foreign_property_type[1]["@graph"][0][SH + "property"] = [ref(BASE + "required-approver")]
    foreign_property_type[1]["@graph"][1]["@id"] = BASE + "required-approver"
    foreign_property_type.append({"@id": BASE + "foreign-property-shapes", "@graph": [
        {"@id": BASE + "required-approver", "@type": [SH + "PropertyShape"]}]})
    unsupported("target-node-property-type-cross-graph", foreign_property_type,
                "PropertyShape declarations must share one graph")
    foreign_property_path = target_node_fixture()
    foreign_property_path[1]["@graph"][0][SH + "property"] = [ref(BASE + "required-approver")]
    foreign_property_path[1]["@graph"][1]["@id"] = BASE + "required-approver"
    foreign_property_path.append({"@id": BASE + "foreign-property-paths", "@graph": [
        {"@id": BASE + "required-approver", SH + "path": [ref(BASE + "approved-by")]}]})
    unsupported("target-node-property-path-cross-graph", foreign_property_path,
                "PropertyShape declarations must share one graph")
    datatype_path = target_node_fixture()
    datatype_path[0]["@graph"].append({
        "@id": BASE + "order-label", "@type": [OWL + "DatatypeProperty"],
        RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]})
    datatype_path[1]["@graph"][1][SH + "path"] = [ref(BASE + "order-label")]
    unsupported("target-node-datatype-path", datatype_path, "relationship PropertyShapes only")

    preview = draft("approval-target-node", "v1", target_node_fixture(), catalog=catalog)
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["targetNode"] == target_key and shape["class"] == "order"
    assert "targetPredicate" not in shape
    published = publish("approval-target-node")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    roundtrip = draft("approval-target-node-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["shapes"] == preview["shapes"] and roundtrip["definition"] == preview["definition"]
    publish("approval-target-node-roundtrip")

    schema = {"tenant": "A", "draft": "approval-target-node-schema"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    adoption = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    revision = write("secWrite", changes=[
        {"op": "set", "table": classes["order"]["relation"], "key": "ordinary", "from": 0,
         "value": {"tenant": "A"}}
    ] + [
        {"op": "set", "table": classes["review"]["relation"], "key": key,
         "from": 0, "value": {"tenant": "A"}}
        for key in ("review-source", target_key)
    ] + [
        {"op": "set", "table": classes["approver"]["relation"], "key": "approver",
         "from": 0, "value": {"tenant": "A"}},
    ])["revision"]
    source_only_revision = write("secWrite", changes=[
        {"op": "set", "table": classes["approver"]["relation"], "key": target_key,
         "from": 0, "value": {"tenant": "A"}},
    ])["revision"]

    def report(rev, at, facts="asserted"):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": rev, "at": at, "facts": facts})

    def target_failure(result):
        assert not result["conforms"] and result["checked"] == 1, result
        issue, = result["results"]
        assert issue["focus"] == target_key
        assert issue["component"] == SH + "MinCountConstraintComponent"
        assert issue["observed"] == 0 and issue["minCount"] == 1
        assert "targetPredicate" not in issue

    assert report(adoption, 10)["checked"] == 0  # The target is absent at the pinned schema revision.
    assert report(source_only_revision, 10)["checked"] == 0  # Same key exists only in review/approver classes.
    subclass_membership_revision = write("secWrite", changes=[
        {"op": "set", "table": classes["express-order"]["relation"], "key": target_key,
         "from": 10, "to": 20, "value": {"tenant": "A"}},
    ])["revision"]
    assert report(subclass_membership_revision, 9)["checked"] == 0
    assert report(subclass_membership_revision, 20)["checked"] == 0
    assert report(source_only_revision, 10)["checked"] == 0  # Recording revision still pins pre-membership state.
    initial = report(subclass_membership_revision, 10)
    target_failure(initial)  # Subclass membership activates the exact target in its effective interval.
    target_failure(report(subclass_membership_revision, 10, "entailed"))
    revision = subclass_membership_revision
    unrelated_trigger = write("ontologyAssert", **scope, assertion="target-node-unrelated-trigger",
                              predicate="review-of", subject="review-source", object="ordinary",
                              source="urn:target-node:test", **{"from": 10, "to": 20})["revision"]
    target_failure(report(unrelated_trigger, 10))  # Not targetObjectsOf(review-of).

    graph = {**scope, "schemaRevision": adoption, "dataRevision": unrelated_trigger,
             "from": 10, "to": 20, "source": "urn:target-node:atomic"}
    subclass_object_write = write("ontologyGraphWrite", **graph, edits=[
        ["connect", "review-of", "subclass-object-review", "review-source", target_key]])
    target_failure(report(subclass_object_write["revision"], 15))
    graph["dataRevision"] = subclass_object_write["revision"]
    unrelated_write = write("ontologyGraphWrite", **graph, edits=[
        ["connect", "approved-by", "ordinary-approval", "ordinary", "approver"]])
    assert report(unrelated_write["revision"], 15)["results"][0]["focus"] == target_key
    target_write = write("ontologyGraphWrite", **{**graph, "dataRevision": unrelated_write["revision"]},
                         edits=[["connect", "approved-by", "target-approval", target_key, "approver"]])
    assert report(target_write["revision"], 10)["conforms"]
    assert report(target_write["revision"], 20)["checked"] == 0  # targetNode membership ends at 20
    target_failure(report(unrelated_write["revision"], 15))
    rejected = write("ontologyGraphWrite", 409,
                     **{**graph, "dataRevision": target_write["revision"], "from": 12, "to": 14},
                     edits=[["disconnect", "approved-by", "target-approval", target_key, "approver"]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 13)["conforms"]

    export_request = {"op": "ontologyAssertions", **scope, "predicate": "approved-by", "entity": target_key,
                      "direction": "outgoing", "at": 15, "revision": target_write["revision"],
                      "includeRetracted": True, "format": "nquads-v1"}
    document = request(export_request)["document"]
    asserted_term = f"<urn:raftdb:vocab:asserted> \"true\"^^<{XSD}boolean>"
    assert asserted_term in document
    document = document.replace(asserted_term, asserted_term.replace('"true"', '"false"'), 1)
    raw = document.encode("utf-8")
    parts = [raw[offset:offset + 96].hex() for offset in range(0, len(raw), 96)]
    import_draft = {"tenant": "A", "draft": "target-node-import-retraction"}
    write("ontologyAssertionImportDraft", **{**scope, **import_draft}, format="nquads-v1",
          base=target_write["revision"], parts=len(parts))
    for index, chunk in enumerate(parts):
        write("ontologyAssertionImportPart", **import_draft, index=index, hex=chunk)
    imported = write("ontologyAssertionImportApply", 409, **import_draft)
    assert imported["outcome"] == "rejected: ontology graph constraint", imported
    assert report(imported["revision"], 15)["conforms"]

    # An incoming assertion can mention the target as its object without changing
    # the targetNode shape's forward PropertyShape path.
    incoming_membership = write("secWrite", changes=[
        {"op": "set", "table": classes["express-order"]["relation"], "key": target_key,
         "from": 25, "to": 30, "value": {"tenant": "A"}},
    ])["revision"]
    incoming = write("ontologyGraphWrite", **{**graph, "dataRevision": incoming_membership,
                                               "from": 25, "to": 30}, edits=[
        ["connect", "approved-by", "target-node-incoming", "ordinary", target_key]])
    target_failure(report(incoming["revision"], 26))
    incoming_document = request({"op": "ontologyAssertions", **scope, "predicate": "approved-by",
                                 "entity": "ordinary", "direction": "outgoing", "at": 26,
                                 "revision": incoming["revision"],
                                 "format": "nquads-v1"})["document"]
    incoming_raw = incoming_document.encode("utf-8")
    incoming_parts = [incoming_raw[offset:offset + 96].hex()
                      for offset in range(0, len(incoming_raw), 96)]
    incoming_import = {"tenant": "A", "draft": "target-node-import-incoming"}
    write("ontologyAssertionImportDraft", **{**scope, **incoming_import}, format="nquads-v1",
          base=incoming["revision"], parts=len(incoming_parts))
    for index, chunk in enumerate(incoming_parts):
        write("ontologyAssertionImportPart", **incoming_import, index=index, hex=chunk)
    accepted_incoming = write("ontologyAssertionImportApply", **incoming_import)
    assert accepted_incoming["outcome"] == "applied", accepted_incoming
    target_failure(report(accepted_incoming["revision"], 26))

    # A target-only focus lookup must not enumerate/fail at the class-wide 1,000-member cap.
    bulk_changes = []
    bulk_revision = accepted_incoming["revision"]
    for index in range(1000):
        bulk_changes.append({"op": "set", "table": classes["express-order"]["relation"],
                             "key": f"bulk-{index:04}", "from": 0, "value": {"tenant": "A"}})
        if len(bulk_changes) == 3:
            bulk_revision = write("secWrite", changes=bulk_changes)["revision"]
            bulk_changes = []
    if bulk_changes:
        bulk_revision = write("secWrite", changes=bulk_changes)["revision"]
    assert report(bulk_revision, 15)["checked"] == 1

    print("PASS: SHACL targetNode exact named-IRI focus, graph/term rejection, recording/valid-time subclass membership, "
          "asserted/entailed snapshots, large-class exact lookup, target-vs-object selection, unrelated-write isolation, "
          "atomic edge rollback and trusted-import enforcement")

def verify_has_value(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "required-approver", "version": "v1"}
    expected = BASE + "mandatory-approver"

    max_endpoint_iri = "urn:" + "x" * 96
    max_preview = draft("required-max-value", "max-value", has_value_fixture(max_endpoint_iri),
                        catalog=scope["catalog"])
    assert max_preview["supported"] and max_preview["shapes"][0]["hasValue"] == max_endpoint_iri
    oversized_endpoint_iri = "urn:" + "x" * 97
    oversized = draft("required-oversized-value", "oversized-value", has_value_fixture(oversized_endpoint_iri),
                      catalog=scope["catalog"])
    assert not oversized["supported"] and "relationship endpoint limit" in oversized["diagnostic"]

    literal_value = has_value_fixture()
    literal_value[1]["@graph"][1][SH + "hasValue"] = [literal(expected)]
    result = draft("required-literal-value", "bad-literal", literal_value, catalog=scope["catalog"])
    assert not result["supported"] and "named IRI" in result["diagnostic"]

    blank_value = has_value_fixture()
    blank_value[1]["@graph"][1][SH + "hasValue"] = [ref("_:required")]
    result = draft("required-blank-value", "bad-blank", blank_value, catalog=scope["catalog"])
    assert not result["supported"] and "Blank RDF identifiers" in result["diagnostic"]

    multiple_values = has_value_fixture()
    multiple_values[1]["@graph"][1][SH + "hasValue"].append(ref(BASE + "another-approver"))
    result = draft("required-multiple-values", "bad-multiple", multiple_values, catalog=scope["catalog"])
    assert not result["supported"] and "once in its shape graph" in result["diagnostic"]

    preview = draft("required-approver-shape", "v1", has_value_fixture(), catalog=scope["catalog"])
    assert preview["supported"]
    shape, = preview["shapes"]
    assert shape["hasValue"] == expected and shape["predicate"] == "approved-by"
    publication = publish("required-approver-shape")
    schema_key = {"tenant": "A", "draft": "required-approver-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    schema_revision = write("ontologySchemaApply", **schema_key, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    order_table = classes["order"]["relation"]
    approver_table = classes["approver"]["relation"]

    def set_entity(table, key):
        return {"op": "set", "table": table, "key": key, "from": 0, "value": {"tenant": "A"}}

    baseline = write("secWrite", changes=[
        set_entity(order_table, "order-1"),
        set_entity(approver_table, expected),
        set_entity(approver_table, BASE + "alternate-approver"),
    ])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": "asserted"})

    def missing(revision, subject, at):
        result = report(revision, at)
        assert not result["conforms"]
        issue, = [item for item in result["results"] if item["focus"] == subject]
        assert issue["component"] == SH + "HasValueConstraintComponent"
        assert issue["expected"] == expected
        return issue

    missing(baseline, "order-1", 5)
    assert report(baseline, 5)["checked"] == 1

    def edge(op, assertion, subject, obj, start, end):
        body = {"op": op, **scope, "assertion": assertion, "predicate": "approved-by",
                "subject": subject, "object": obj, "source": "urn:has-value:test", "from": start, "to": end}
        return write(op, **{k: v for k, v in body.items() if k != "op"})

    # A different object does not satisfy the required IRI.
    alternative = edge("ontologyAssert", "alternate-edge", "order-1", BASE + "alternate-approver", 0, 20)
    missing(alternative["revision"], "order-1", 5)

    # Exact IRI/object-ID equality satisfies the shape only while the edge is active.
    initial = edge("ontologyAssert", "required-edge", "order-1", expected, 0, 20)
    assert report(initial["revision"], 5)["conforms"]
    missing(initial["revision"], "order-1", 20)

    graph = {"tenant": "A", "catalog": scope["catalog"], "version": scope["version"],
             "schemaRevision": schema_revision, "dataRevision": initial["revision"],
             "from": 10, "to": 20, "source": "urn:has-value:graph"}
    rejected_create = write("ontologyGraphWrite", 409, **graph, edits=[
        ["create", "order", "rollback-order", {}],
        ["connect", "approved-by", "wrong-required-edge", "rollback-order", BASE + "alternate-approver"],
    ])
    assert rejected_create["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 15,
                    "plan": {"op": "scan", "table": order_table, "key": "rollback-order"}})["rows"] == []

    rejected_remove = write("ontologyGraphWrite", 409, **graph, edits=[
        ["disconnect", "approved-by", "required-edge", "order-1", expected],
    ])
    assert rejected_remove["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected_remove["revision"], 15)["conforms"]

    corrected = write("ontologyGraphWrite", **graph, edits=[
        ["connect", "approved-by", "replacement-required-edge", "order-1", expected],
        ["disconnect", "approved-by", "required-edge", "order-1", expected],
    ])
    assert report(corrected["revision"], 5)["conforms"]
    assert report(corrected["revision"], 10)["conforms"]
    missing(corrected["revision"], "order-1", 20)
    # Corrections preserve the earlier bitemporal view.
    assert report(initial["revision"], 10)["conforms"]
    print("PASS: SHACL hasValue exact named-IRI profile, rejection cases, snapshot and atomic temporal enforcement")


def disjoint_fixture():
    return [
        {"@id": MODEL, "@graph": [
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplier", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplied-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")]},
            {"@id": BASE + "approved-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")]},
            {"@id": BASE + "other-source", "@type": [OWL + "Class"]},
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:distinct-supplier")]},
            {"@id": "_:distinct-supplier", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "supplied-by")], SH + "disjoint": [ref(BASE + "approved-by")]},
        ]},
    ]


def verify_disjoint(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "disjoint-links", "version": "v1"}
    model = disjoint_fixture()

    literal_path = disjoint_fixture()
    literal_path[1]["@graph"][1][SH + "disjoint"] = [literal(BASE + "approved-by")]
    rejected = draft("disjoint-literal-path", "bad-literal", literal_path, catalog=scope["catalog"])
    assert not rejected["supported"] and "named IRI" in rejected["diagnostic"]

    blank_path = disjoint_fixture()
    blank_path[1]["@graph"][1][SH + "disjoint"] = [ref("_:path")]
    rejected = draft("disjoint-blank-path", "bad-blank", blank_path, catalog=scope["catalog"])
    assert not rejected["supported"] and "Blank RDF identifiers" in rejected["diagnostic"]

    multiple_paths = disjoint_fixture()
    multiple_paths[1]["@graph"][1][SH + "disjoint"].append(ref(BASE + "missing-path"))
    rejected = draft("disjoint-multiple-paths", "bad-multiple", multiple_paths, catalog=scope["catalog"])
    assert not rejected["supported"] and "once in its shape graph" in rejected["diagnostic"]

    cross_graph = disjoint_fixture()
    cross_graph[1]["@graph"][1].pop(SH + "disjoint")
    cross_graph[0]["@graph"].append(
        {"@id": "_:distinct-supplier", SH + "disjoint": [ref(BASE + "approved-by")]}
    )
    rejected = draft("disjoint-wrong-graph", "bad-graph", cross_graph, catalog=scope["catalog"])
    assert not rejected["supported"] and "once in its shape graph" in rejected["diagnostic"]

    wrong_source = disjoint_fixture()
    wrong_source[0]["@graph"][4][RDFS + "subClassOf"] = [ref(BASE + "order")]
    wrong_source[0]["@graph"][3][RDFS + "domain"] = [ref(BASE + "other-source")]
    rejected = draft("disjoint-wrong-source", "bad-source", wrong_source, catalog=scope["catalog"])
    assert not rejected["supported"] and "share the focus class" in rejected["diagnostic"]

    preview = draft("disjoint-order-shape", "v1", model, catalog=scope["catalog"])
    assert preview["supported"]
    shape, = preview["shapes"]
    assert shape["predicate"] == "supplied-by" and shape["disjoint"] == "approved-by"
    publication = publish("disjoint-order-shape")
    schema_key = {"tenant": "A", "draft": "disjoint-order-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    schema_revision = write("ontologySchemaApply", **schema_key, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    order_table = classes["order"]["relation"]
    supplier_table = classes["supplier"]["relation"]

    def set_entity(table, key):
        return {"op": "set", "table": table, "key": key, "from": 0, "value": {"tenant": "A"}}

    baseline = write("secWrite", changes=[
        set_entity(order_table, "order-1"),
        set_entity(supplier_table, "supplier-a"),
        set_entity(supplier_table, "supplier-b"),
    ])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": "asserted"})

    def assert_violation(revision, at, expected_value):
        result = report(revision, at)
        assert not result["conforms"] and result["checked"] == 1
        issue, = result["results"]
        assert issue["component"] == SH + "DisjointConstraintComponent"
        assert issue["predicate"] == "supplied-by" and issue["disjoint"] == "approved-by"
        assert issue["value"] == expected_value

    def edge(op, assertion, predicate, obj, start, end):
        fields = {"tenant": "A", "catalog": scope["catalog"], "version": scope["version"],
                  "assertion": assertion, "predicate": predicate, "subject": "order-1", "object": obj,
                  "source": "urn:disjoint:test", "from": start, "to": end}
        return write(op, **fields)

    first = edge("ontologyAssert", "supplied-a", "supplied-by", "supplier-a", 0, 20)["revision"]
    distinct = edge("ontologyAssert", "approved-b", "approved-by", "supplier-b", 0, 20)["revision"]
    assert report(distinct, 5)["conforms"]

    # A trusted assertion import that would create a shared value is rejected atomically.
    exported = request({"op": "ontologyAssertions", **scope, "predicate": "approved-by", "entity": "order-1",
                        "direction": "outgoing", "at": 5, "revision": distinct, "format": "nquads-v1"})["document"]
    imported_overlap = exported.replace('"approved-b"', '"imported-overlap"', 1).replace('"supplier-b"', '"supplier-a"', 1)
    raw = imported_overlap.encode("utf-8")
    chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
    import_key = {"tenant": "A", "draft": "disjoint-import-overlap"}
    write("ontologyAssertionImportDraft", **{**scope, **import_key}, base=distinct, format="nquads-v1", parts=len(chunks))
    for index, chunk in enumerate(chunks):
        write("ontologyAssertionImportPart", **import_key, index=index, hex=chunk)
    import_rejected = write("ontologyAssertionImportApply", 409, **import_key)
    assert import_rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(distinct, 5)["conforms"]

    overlap = edge("ontologyAssert", "approved-a", "approved-by", "supplier-a", 5, 10)["revision"]
    assert report(overlap, 4)["conforms"]
    assert_violation(overlap, 5, "supplier-a")
    assert report(overlap, 10)["conforms"]

    graph = {"tenant": "A", "catalog": scope["catalog"], "version": scope["version"],
             "schemaRevision": schema_revision, "dataRevision": overlap,
             "from": 10, "to": 15, "source": "urn:disjoint:atomic"}
    rejected = write("ontologyGraphWrite", 409, **graph, edits=[
        ["connect", "approved-by", "atomic-overlap", "order-1", "supplier-a"],
    ])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 12)["conforms"]

    corrected = write("ontologyGraphWrite", **graph, edits=[
        ["disconnect", "supplied-by", "supplied-a", "order-1", "supplier-a"],
        ["connect", "supplied-by", "supplied-b", "order-1", "supplier-b"],
        ["disconnect", "approved-by", "approved-b", "order-1", "supplier-b"],
        ["connect", "approved-by", "approved-a-at-10", "order-1", "supplier-a"],
    ])
    assert report(corrected["revision"], 9)["conforms"] is False
    assert report(corrected["revision"], 12)["conforms"]
    assert report(corrected["revision"], 15)["conforms"]
    # The pinned pre-correction view retains its original relationship values.
    assert report(overlap, 12)["conforms"]
    print("PASS: SHACL disjoint exact relationship-value sets, import rejections, snapshots and temporal atomic correction")



def equals_fixture():
    model = disjoint_fixture()
    shape = model[1]["@graph"][1]
    shape.pop(SH + "disjoint")
    shape[SH + "equals"] = [ref(BASE + "approved-by")]
    return model


def verify_equals(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "equals-links", "version": "v1"}
    model = equals_fixture()

    literal_path = equals_fixture()
    literal_path[1]["@graph"][1][SH + "equals"] = [literal(BASE + "approved-by")]
    rejected = draft("equals-literal-path", "bad-literal", literal_path, catalog=scope["catalog"])
    assert not rejected["supported"] and "named IRI" in rejected["diagnostic"]

    blank_path = equals_fixture()
    blank_path[1]["@graph"][1][SH + "equals"] = [ref("_:path")]
    rejected = draft("equals-blank-path", "bad-blank", blank_path, catalog=scope["catalog"])
    assert not rejected["supported"] and "Blank RDF identifiers" in rejected["diagnostic"]

    multiple_paths = equals_fixture()
    multiple_paths[1]["@graph"][1][SH + "equals"].append(ref(BASE + "missing-path"))
    rejected = draft("equals-multiple-paths", "bad-multiple", multiple_paths, catalog=scope["catalog"])
    assert not rejected["supported"] and "once in its shape graph" in rejected["diagnostic"]

    cross_graph = equals_fixture()
    cross_graph[1]["@graph"][1].pop(SH + "equals")
    cross_graph[0]["@graph"].append(
        {"@id": "_:distinct-supplier", SH + "equals": [ref(BASE + "approved-by")]}
    )
    rejected = draft("equals-wrong-graph", "bad-graph", cross_graph, catalog=scope["catalog"])
    assert not rejected["supported"] and "once in its shape graph" in rejected["diagnostic"]

    wrong_source = equals_fixture()
    wrong_source[0]["@graph"][3][RDFS + "domain"] = [ref(BASE + "other-source")]
    rejected = draft("equals-wrong-source", "bad-source", wrong_source, catalog=scope["catalog"])
    assert not rejected["supported"] and "share its declared source class" in rejected["diagnostic"]

    preview = draft("equals-order-shape", "v1", model, catalog=scope["catalog"])
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["predicate"] == "supplied-by" and shape["equals"] == "approved-by"
    publish("equals-order-shape")
    schema_key = {"tenant": "A", "draft": "equals-order-adoption"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    schema_revision = write("ontologySchemaApply", **schema_key, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    order_table = classes["order"]["relation"]
    supplier_table = classes["supplier"]["relation"]

    def set_entity(table, key):
        return {"op": "set", "table": table, "key": key, "from": 0, "value": {"tenant": "A"}}

    baseline = write("secWrite", changes=[
        set_entity(order_table, "order-1"),
        set_entity(supplier_table, "supplier-a"),
        set_entity(supplier_table, "supplier-b"),
    ])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at,
                        "facts": "asserted"})

    def assert_values(revision, at, expected):
        result = report(revision, at)
        assert not result["conforms"] and result["checked"] == 1, result
        assert {issue["value"] for issue in result["results"]} == set(expected), result
        assert all(issue["component"] == SH + "EqualsConstraintComponent" and
                   issue["predicate"] == "supplied-by" and issue["equals"] == "approved-by"
                   for issue in result["results"]), result

    def edge(op, assertion, predicate, obj, start, end):
        fields = {"tenant": "A", "catalog": scope["catalog"], "version": scope["version"],
                  "assertion": assertion, "predicate": predicate, "subject": "order-1", "object": obj,
                  "source": "urn:equals:test", "from": start, "to": end}
        return write(op, **fields)

    assert report(baseline, 5)["conforms"]  # Two empty value sets are equal.
    left = edge("ontologyAssert", "supplied-a", "supplied-by", "supplier-a", 0, 20)["revision"]
    assert_values(left, 5, ["supplier-a"])  # Empty-vs-nonempty is a violation.
    right = edge("ontologyAssert", "approved-b", "approved-by", "supplier-b", 0, 20)["revision"]
    assert_values(right, 5, ["supplier-a", "supplier-b"])  # Both asymmetric differences are reported.
    matched = edge("ontologyAssert", "approved-a", "approved-by", "supplier-a", 0, 20)["revision"]
    corrected = edge("ontologyRetract", "approved-b", "approved-by", "supplier-b", 0, 20)["revision"]
    assert report(corrected, 5)["conforms"]

    # Replacing the comparison value through trusted assertion import must roll back.
    exported = request({"op": "ontologyAssertions", **scope, "predicate": "approved-by", "entity": "order-1",
                        "direction": "outgoing", "at": 5, "revision": corrected, "format": "nquads-v1"})["document"]
    imported_mismatch = exported.replace('"approved-a"', '"imported-equals"', 1).replace('"supplier-a"', '"supplier-b"', 1)
    raw = imported_mismatch.encode("utf-8")
    chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
    import_key = {"tenant": "A", "draft": "equals-import-mismatch"}
    write("ontologyAssertionImportDraft", **{**scope, **import_key}, base=corrected, format="nquads-v1",
          parts=len(chunks))
    for index, chunk in enumerate(chunks):
        write("ontologyAssertionImportPart", **import_key, index=index, hex=chunk)
    import_rejected = write("ontologyAssertionImportApply", 409, **import_key)
    assert import_rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(corrected, 5)["conforms"]

    # Source sets differ only on [5,10); the end remains half-open.
    temporal = edge("ontologyAssert", "approved-b-temporal", "approved-by", "supplier-b", 5, 10)["revision"]
    assert report(temporal, 4)["conforms"]
    assert_values(temporal, 5, ["supplier-b"])
    assert report(temporal, 10)["conforms"]

    graph = {"tenant": "A", "catalog": scope["catalog"], "version": scope["version"],
             "schemaRevision": schema_revision, "dataRevision": temporal,
             "from": 10, "to": 15, "source": "urn:equals:atomic"}
    rejected_write = write("ontologyGraphWrite", 409, **graph, edits=[
        ["connect", "approved-by", "approved-b-at-10", "order-1", "supplier-b"],
    ])
    assert rejected_write["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected_write["revision"], 12)["conforms"]

    fixed = write("ontologyGraphWrite", **graph, edits=[
        ["disconnect", "supplied-by", "supplied-a", "order-1", "supplier-a"],
        ["connect", "supplied-by", "supplied-b-at-10", "order-1", "supplier-b"],
        ["disconnect", "approved-by", "approved-a", "order-1", "supplier-a"],
        ["connect", "approved-by", "approved-b-at-10", "order-1", "supplier-b"],
    ])
    assert_values(fixed["revision"], 9, ["supplier-b"])
    assert report(fixed["revision"], 12)["conforms"]
    assert report(fixed["revision"], 15)["conforms"]
    assert report(corrected, 12)["conforms"]
    print("PASS: SHACL equals exact relationship sets, both asymmetric results, import rollback and half-open temporal writes")


def numeric_bounds_fixture(*, shapes=True, total_range=XSD + "decimal", total_min=None,
                           total_min_type=None, total_lexical=None, declared_datatype=False):
    total_min = total_min if total_min is not None else "0.10"
    total_min_type = total_min_type if total_min_type is not None else total_range
    model = {"@id": MODEL, "@graph": [
        {"@id": BASE + "order", "@type": [OWL + "Class"]},
        {"@id": BASE + "total", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(total_range)]},
        {"@id": BASE + "sequence", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "integer")]},
    ]}
    if not shapes:
        return [model]
    total_shape = {"@id": "_:total-bounds", "@type": [SH + "PropertyShape"],
                   SH + "path": [ref(BASE + "total")],
                   SH + "minInclusive": [literal(total_lexical if total_lexical is not None else total_min,
                                                   total_min_type)],
                   SH + "maxInclusive": [literal("10.00", total_range)]}
    if declared_datatype:
        total_shape[SH + "datatype"] = [ref(total_range)]
    sequence_shape = {"@id": "_:sequence-bounds", "@type": [SH + "PropertyShape"],
                      SH + "path": [ref(BASE + "sequence")],
                      SH + "minInclusive": [literal("9007199254740993", XSD + "integer")],
                      SH + "maxInclusive": [literal("9007199254740995", XSD + "integer")]}
    return [model, {"@id": SHAPES, "@graph": [
        {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "order")],
         SH + "property": [ref("_:total-bounds"), ref("_:sequence-bounds")]},
        total_shape, sequence_shape,
    ]}]


def property_has_value_fixture(*, shapes=True):
    model = {"@id": MODEL, "@graph": [
        {"@id": BASE + "order", "@type": [OWL + "Class"]},
        {"@id": BASE + "label", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]},
        {"@id": BASE + "score", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "decimal")]},
        {"@id": BASE + "sequence", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "integer")]},
    ]}
    if not shapes:
        return [model]
    return [model, {"@id": SHAPES, "@graph": [
        {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "order")],
         SH + "property": [ref("_:label-value"), ref("_:score-value"), ref("_:sequence-value")]},
        {"@id": "_:label-value", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + "label")], SH + "datatype": [ref(XSD + "string")],
         SH + "hasValue": [literal("priority", XSD + "string")]},
        {"@id": "_:score-value", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + "score")], SH + "datatype": [ref(XSD + "decimal")],
         SH + "hasValue": [literal("3.500", XSD + "decimal")]},
        {"@id": "_:sequence-value", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + "sequence")], SH + "datatype": [ref(XSD + "integer")],
         SH + "hasValue": [literal("9007199254740993", XSD + "integer")]},
    ]}]


def verify_property_has_value(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "property-has-value", "version": "v1"}
    datatype_catalog = "property-datatype-only"

    # A datatype declaration is independently useful to an RDF/SHACL consumer,
    # even when the versioned adopted property already carries the same type.
    datatype_only = property_has_value_fixture()
    expected_types = {
        BASE + "label": XSD + "string",
        BASE + "score": XSD + "decimal",
        BASE + "sequence": XSD + "integer",
    }
    for property_shape in datatype_only[1]["@graph"]:
        if SH + "path" not in property_shape:
            continue
        path = property_shape[SH + "path"][0]["@id"]
        property_shape.pop(SH + "hasValue")
        property_shape[SH + "datatype"] = [ref(expected_types[path])]
    only_datatype = draft("property-value-datatype-only", "datatype-only", datatype_only,
                          catalog=datatype_catalog)
    assert only_datatype["supported"]
    assert {shape["datatype"] for shape in only_datatype["shapes"]} == set(expected_types.values())
    datatype_count = property_has_value_fixture()
    datatype_count[1]["@graph"][1].pop(SH + "hasValue")
    datatype_count[1]["@graph"][1][SH + "minCount"] = [literal("1", XSD + "integer")]
    datatype_count[1]["@graph"][1][SH + "datatype"] = [ref(XSD + "string")]
    result = draft("property-value-datatype-min-count", "unsupported-datatype-count", datatype_count,
                   catalog=scope["catalog"])
    assert not result["supported"]

    mismatched_datatype = property_has_value_fixture()
    mismatched_datatype[1]["@graph"][2][SH + "datatype"] = [ref(XSD + "integer")]
    result = draft("property-value-datatype-range-mismatch", "bad-datatype-range", mismatched_datatype,
                   catalog=scope["catalog"])
    assert not result["supported"] and "sh:datatype" in result["diagnostic"]
    unsupported_datatype = property_has_value_fixture()
    unsupported_datatype[1]["@graph"][1][SH + "datatype"] = [ref(XSD + "boolean")]
    result = draft("property-value-unsupported-datatype", "bad-datatype", unsupported_datatype,
                   catalog=scope["catalog"])
    assert not result["supported"] and "sh:datatype" in result["diagnostic"]
    tagged_datatype = property_has_value_fixture()
    tagged_datatype[1]["@graph"][1][SH + "datatype"] = [{"@value": XSD + "string", "@language": "en"}]
    result = draft("property-value-tagged-datatype", "tagged-datatype", tagged_datatype,
                   catalog=scope["catalog"])
    assert not result["supported"] and "sh:datatype" in result["diagnostic"]
    path_datatype = fixture()
    path_datatype[1]["@graph"][1][SH + "datatype"] = [ref(XSD + "string")]
    result = draft("property-value-relationship-datatype", "relationship-datatype", path_datatype,
                   catalog=scope["catalog"])
    assert not result["supported"] and "datatype" in result["diagnostic"]

    wrong_string_type = property_has_value_fixture()
    wrong_string_type[1]["@graph"][1][SH + "hasValue"] = [literal("priority", XSD + "normalizedString")]
    result = draft("property-value-wrong-string-type", "bad-string-type", wrong_string_type,
                   catalog=scope["catalog"])
    assert not result["supported"] and "must use xsd:string" in result["diagnostic"]
    wrong_numeric_type = property_has_value_fixture()
    wrong_numeric_type[1]["@graph"][2][SH + "hasValue"] = [literal("3.5", XSD + "integer")]
    result = draft("property-value-wrong-numeric-type", "bad-numeric-type", wrong_numeric_type,
                   catalog=scope["catalog"])
    assert not result["supported"] and "datatype must match" in result["diagnostic"]
    malformed_numeric = property_has_value_fixture()
    malformed_numeric[1]["@graph"][2][SH + "hasValue"] = [literal("3e0", XSD + "decimal")]
    result = draft("property-value-malformed-numeric", "bad-lexical", malformed_numeric,
                   catalog=scope["catalog"])
    assert not result["supported"] and "lexical form" in result["diagnostic"]

    unconstrained = draft("property-value-unconstrained", "v1", property_has_value_fixture(shapes=False),
                          catalog=scope["catalog"])
    assert unconstrained["supported"]
    publish("property-value-unconstrained")
    schema_v1_key = {"tenant": "A", "draft": "property-value-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema_v1_key}, parts=0)
    schema_v1 = request({"op": "ontologySchemaPreview", **schema_v1_key})
    schema_v1_revision = write("ontologySchemaApply", **schema_v1_key, base=schema_v1["base"])["schemaRevision"]
    order_table = schema_v1["classes"]["order"]["relation"]
    fields = {prop["id"]: prop["field"] for prop in schema_v1["classes"]["order"]["properties"]}

    publish("property-value-datatype-only")
    datatype_scope = {"tenant": "A", "catalog": datatype_catalog, "version": "datatype-only"}
    datatype_schema_key = {"tenant": "A", "draft": "property-value-datatype-schema"}
    write("ontologySchemaDraft", **{**datatype_scope, **datatype_schema_key}, parts=0)
    datatype_schema = request({"op": "ontologySchemaPreview", **datatype_schema_key})
    datatype_schema_revision = write(
        "ontologySchemaApply", **datatype_schema_key, base=datatype_schema["base"]
    )["schemaRevision"]
    datatype_table = datatype_schema["classes"]["order"]["relation"]
    optional_row = write("secWrite", changes=[{
        "op": "set", "table": datatype_table, "key": "datatype-optional-missing",
        "from": 0, "to": 50, "value": {"tenant": "A"},
    }])["revision"]

    def datatype_report(revision, at):
        return request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": datatype_catalog,
                        "version": "datatype-only", "revision": revision, "at": at, "facts": "asserted"})

    assert datatype_report(optional_row, 5)["conforms"]
    valid_datatype_row = write("ontologyGraphWrite", tenant="A", catalog=datatype_catalog,
        version="datatype-only", schemaRevision=datatype_schema_revision, dataRevision=optional_row,
        **{"from": 10, "to": 20}, edits=[["create", "order", "datatype-valid", {
            "label": "typed string",
            "score": {"$raftdb.scalar/v1": {"type": "decimal", "value": "0.10"}},
            "sequence": {"$raftdb.scalar/v1": {"type": "bigint", "value": "9007199254740993"}},
        }]])["revision"]
    assert datatype_report(valid_datatype_row, 15)["conforms"]
    assert datatype_report(valid_datatype_row, 5)["conforms"]
    rejected_datatype_batch = write("ontologyGraphWrite", 400, tenant="A", catalog=datatype_catalog,
        version="datatype-only", schemaRevision=datatype_schema_revision, dataRevision=valid_datatype_row,
        **{"from": 20, "to": 30}, edits=[
            ["create", "order", "datatype-batch-good", {
                "label": "atomic",
                "score": {"$raftdb.scalar/v1": {"type": "decimal", "value": "1.25"}},
                "sequence": {"$raftdb.scalar/v1": {"type": "bigint", "value": "9007199254740994"}},
            }],
            ["create", "order", "datatype-batch-wrong-type", {
                "label": "wrong",
                "score": {"$raftdb.scalar/v1": {"type": "bigint", "value": "1"}},
                "sequence": {"$raftdb.scalar/v1": {"type": "bigint", "value": "9007199254740994"}},
            }],
        ])
    assert rejected_datatype_batch["error"] == "Invalid secured operation"
    for key in ("datatype-batch-good", "datatype-batch-wrong-type"):
        assert request({"op": "query", "at": 25,
                        "plan": {"op": "scan", "table": datatype_table, "key": key}})["rows"] == []
    assert datatype_report(valid_datatype_row, 25)["conforms"]

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    def set_record(key, start, end, label, score, sequence):
        value = {"tenant": "A"}
        if label is not None:
            value[fields["label"]] = label
        if score is not None:
            value[fields["score"]] = scalar("decimal", score)
        if sequence is not None:
            value[fields["sequence"]] = scalar("bigint", sequence)
        change = {"op": "set", "table": order_table, "key": key, "from": start, "value": value}
        if end is not None:
            change["to"] = end
        return change

    constrained = draft("property-value-constrained", "v2", property_has_value_fixture(),
                        catalog=scope["catalog"])
    assert constrained["supported"] and len(constrained["shapes"]) == 3
    shapes = constrained["shapes"]
    assert {shape["propertyType"] for shape in shapes} == {"string", "decimal", "bigint"}
    assert {shape["datatype"] for shape in shapes} == {XSD + "string", XSD + "decimal", XSD + "integer"}
    publication = publish("property-value-constrained")
    exported = request({"op": "ontologyExport", "tenant": "A", "catalog": scope["catalog"],
                        "version": "v2", "format": "nquads-v1"})["document"]
    imported = draft("property-value-roundtrip", "v3", exported, "nquads-v1", catalog=scope["catalog"])
    assert imported == constrained
    publish("property-value-roundtrip")

    schema_key = {"tenant": "A", "draft": "property-value-schema-v2"}
    write("ontologySchemaDraft", **{**scope, "version": "v2", **schema_key}, parts=0)
    schema_v2 = request({"op": "ontologySchemaPreview", **schema_key})
    schema_v2_revision = write("ontologySchemaApply", **schema_key, base=schema_v2["base"])["schemaRevision"]

    mismatched = write("secWrite", changes=[
        set_record("priority-order", 0, 10, "ordinary", "3.6", "9007199254740992"),
    ])["revision"]
    mismatched = write("secWrite", changes=[
        set_record("missing-order", 0, 10, None, None, None),
    ])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": scope["catalog"],
                        "version": "v2", "revision": revision, "at": at, "facts": "asserted"})

    lexical_mismatch = write("secWrite", changes=[
        set_record("lexical-order", 0, 10, "priority", "3.5", "9007199254740993"),
    ])["revision"]
    lexical_report = report(lexical_mismatch, 5)
    lexical_issues = [issue for issue in lexical_report["results"]
                      if issue["component"] == SH + "HasValueConstraintComponent"
                      and issue.get("value") == scalar("decimal", "3.5")
                      and issue.get("expected") == scalar("decimal", "3.500")]
    assert not lexical_report["conforms"] and len(lexical_issues) == 1
    assert lexical_issues[0]["value"] == scalar("decimal", "3.5")
    assert lexical_issues[0]["expected"] == scalar("decimal", "3.500")

    assert mismatched >= schema_v2_revision
    assert report(schema_v2_revision, 5)["conforms"]
    invalid = report(mismatched, 5)
    assert not invalid["conforms"] and invalid["checked"] == 6
    assert {issue["component"] for issue in invalid["results"]} == {SH + "HasValueConstraintComponent"}
    assert len({json.dumps(issue["expected"], sort_keys=True) for issue in invalid["results"]}) == 3
    assert sum("value" not in issue for issue in invalid["results"]) == 3
    rounded_collision = [issue for issue in invalid["results"]
                         if issue.get("focus") == "priority-order" and issue.get("property") == "sequence"]
    assert len(rounded_collision) == 1, rounded_collision
    assert rounded_collision[0]["value"] == scalar("bigint", "9007199254740992")
    assert rounded_collision[0]["expected"] == scalar("bigint", "9007199254740993")

    valid = write("ontologyGraphWrite", tenant="A", catalog=scope["catalog"], version="v2",
                  schemaRevision=schema_v2_revision, dataRevision=lexical_mismatch,
                  **{"from": 10, "to": 20}, edits=[["create", "order", "valid-order", {
                      "label": "priority", "score": scalar("decimal", "3.500"),
                      "sequence": scalar("bigint", "9007199254740993")
                  }]])["revision"]
    assert report(valid, 15)["conforms"] and not report(valid, 5)["conforms"]

    rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=scope["catalog"], version="v2",
                     schemaRevision=schema_v2_revision, dataRevision=valid, **{"from": 20, "to": 30},
                     edits=[["create", "order", "invalid-order", {
                         "label": "priority", "score": scalar("decimal", "3.5"),
                         "sequence": scalar("bigint", "9007199254740993")
                     }]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    rows = request({"op": "query", "at": 25, "plan": {"op": "scan", "table": order_table,
                                                        "key": "invalid-order"}})["rows"]
    assert rows == []
    rounded_rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=scope["catalog"], version="v2",
        schemaRevision=schema_v2_revision, dataRevision=valid, **{"from": 30, "to": 40},
        edits=[["create", "order", "invalid-rounded-integer-order", {
            "label": "priority", "score": scalar("decimal", "3.500"),
            "sequence": scalar("bigint", "9007199254740992")
        }]])
    assert rounded_rejected["outcome"] == "rejected: ontology graph constraint"
    rounded_rows = request({"op": "query", "at": 35, "plan": {"op": "scan", "table": order_table,
                                                                "key": "invalid-rounded-integer-order"}})["rows"]
    assert rounded_rows == []
    assert report(valid, 15)["publicationRevision"] == publication
    print("PASS: typed property sh:hasValue exact datatype parsing, RDF round trip, snapshot and atomic temporal enforcement")



def verify_datatype_in(request, write, draft, publish):
    catalog = "datatype-property-in"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    base_values = {
        BASE + "label": [literal("pending", XSD + "string"), literal("approved", XSD + "string")],
        BASE + "score": [literal("0.10", XSD + "decimal"), literal("0.20", XSD + "decimal")],
        BASE + "sequence": [literal("4", XSD + "integer"), literal("9007199254740993", XSD + "integer")],
    }

    def fixture(values=None):
        document = property_has_value_fixture()
        shape_graph = document[1]["@graph"]
        entries = values or base_values
        paths = {BASE + "label": "_:label-value", BASE + "score": "_:score-value",
                 BASE + "sequence": "_:sequence-value"}
        for property_iri, list_values in entries.items():
            shape = next(node for node in shape_graph if node.get("@id") == paths[property_iri])
            shape.pop(SH + "hasValue")
            head = f"_:in-{property_iri[len(BASE):]}-0"
            shape[SH + "in"] = [ref(head)]
            for index, value in enumerate(list_values):
                cell = f"_:in-{property_iri[len(BASE):]}-{index}"
                tail = f"_:in-{property_iri[len(BASE):]}-{index + 1}" if index + 1 < len(list_values) else RDF + "nil"
                shape_graph.append({ "@id": cell, RDF + "first": [value], RDF + "rest": [ref(tail)] })
        return document

    # Seed legacy data under an unconstrained version, then apply sh:in in v1.
    legacy_model = property_has_value_fixture(shapes=False)
    legacy = draft("datatype-in-legacy", "v0", legacy_model, catalog=catalog)
    assert legacy["supported"]
    publish("datatype-in-legacy")
    legacy_schema_draft = "datatype-in-legacy-schema"
    write("ontologySchemaDraft", tenant="A", catalog=catalog, version="v0",
          draft=legacy_schema_draft, parts=0)
    legacy_plan = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": legacy_schema_draft})
    write("ontologySchemaApply", tenant="A", draft=legacy_schema_draft, base=legacy_plan["base"])
    legacy_order = legacy_plan["classes"]["order"]
    legacy_table = legacy_order["relation"]
    legacy_fields = {prop["id"]: prop["field"] for prop in legacy_order["properties"]}

    def legacy_row(key, label, score, sequence):
        return {"op": "set", "table": legacy_table, "key": key, "from": 0, "to": 10,
                "value": {"tenant": "A", legacy_fields["label"]: label,
                          legacy_fields["score"]: {"$raftdb.scalar/v1": {"type": "decimal", "value": score}},
                          legacy_fields["sequence"]: {"$raftdb.scalar/v1": {"type": "bigint", "value": sequence}}}}

    for legacy_change in (
        legacy_row("in-valid", "approved", "0.10", "9007199254740993"),
        legacy_row("in-invalid-string", "blocked", "0.10", "4"),
        legacy_row("in-invalid-decimal-lexical", "approved", "0.100", "4"),
        legacy_row("in-invalid-integer-above", "approved", "0.10", "9007199254740994"),
        legacy_row("in-invalid-integer-rounds-down", "approved", "0.10", "9007199254740992"),
    ):
        write("secWrite", changes=[legacy_change])

    malformed_range = dict(base_values)
    malformed_range[BASE + "sequence"] = [literal("4", XSD + "byte"), literal("9", XSD + "integer")]
    rejected = draft("datatype-in-range-mismatch", "bad-range", fixture(malformed_range), catalog=catalog)
    assert not rejected["supported"], "SHACL sh:in must reject literal datatype mismatches"

    noncanonical_integer = dict(base_values)
    noncanonical_integer[BASE + "sequence"] = [literal("04", XSD + "integer")]
    rejected = draft("datatype-in-noncanonical-integer", "bad-integer-lexical",
                     fixture(noncanonical_integer), catalog=catalog)
    assert not rejected["supported"], "SHACL sh:in must reject integer lexicals the scalar engine cannot preserve"

    tagged_values = dict(base_values)
    tagged_values[BASE + "label"] = [{"@value": "approved", "@language": "en"}]
    rejected = draft("datatype-in-language-tag", "bad-language", fixture(tagged_values), catalog=catalog)
    assert not rejected["supported"], "SHACL datatype-property sh:in must reject language-tagged literals"

    iri_values = dict(base_values)
    iri_values[BASE + "label"] = [ref(BASE + "approved")]
    rejected = draft("datatype-in-iri-member", "bad-iri-member", fixture(iri_values), catalog=catalog)
    assert not rejected["supported"], "SHACL datatype-property sh:in must reject IRI list members"

    preview = draft("datatype-in", "v1", fixture(), catalog=catalog)
    assert preview["supported"], preview
    assert len(preview["shapes"]) == 3, preview
    shapes = {shape["property"]: shape for shape in preview["shapes"]}
    assert shapes["label"]["allowedValues"] == ["pending", "approved"]
    assert [typed_values for typed_values in shapes["score"]["allowedValues"]] == [
        {"$raftdb.scalar/v1": {"type": "decimal", "value": "0.10"}},
        {"$raftdb.scalar/v1": {"type": "decimal", "value": "0.20"}},
    ]
    assert [typed_values for typed_values in shapes["sequence"]["allowedValues"]] == [
        {"$raftdb.scalar/v1": {"type": "bigint", "value": "4"}},
        {"$raftdb.scalar/v1": {"type": "bigint", "value": "9007199254740993"}},
    ]
    publish("datatype-in")

    exported = request({"op": "ontologyExport", "tenant": "A", "catalog": catalog,
                        "version": "v1", "format": "nquads-v1"})["document"]
    roundtrip = draft("datatype-in-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip == preview

    schema_key = {"tenant": "A", "draft": "datatype-in-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    applied = write("ontologySchemaApply", **schema_key, base=plan["base"])
    order = plan["classes"]["order"]
    table = order["relation"]
    fields = {prop["id"]: prop["field"] for prop in order["properties"]}

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    def row(key, label=None, score=None, sequence=None, start=0, end=10):
        value = {"tenant": "A"}
        if label is not None:
            value[fields["label"]] = label
        if score is not None:
            value[fields["score"]] = scalar("decimal", score)
        if sequence is not None:
            value[fields["sequence"]] = scalar("bigint", sequence)
        return {"op": "set", "table": table, "key": key, "from": start, "to": end, "value": value}

    assert table == legacy_table and fields == legacy_fields
    recorded = write("secWrite", changes=[
        row("in-post-activation-valid", "approved", "0.10", "4"),
    ])["revision"]

    legacy_snapshot = request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": catalog,
                               "version": "v0", "revision": recorded, "at": 5, "facts": "asserted"})
    assert legacy_snapshot["conforms"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": catalog,
                        "version": "v1", "revision": revision, "at": at, "facts": "asserted"})

    invalid = report(recorded, 5)
    assert not invalid["conforms"] and len(invalid["results"]) == 4
    issues = {issue["property"]: issue for issue in invalid["results"]}
    assert set(issues) == {"label", "score", "sequence"}
    assert issues["label"]["component"] == SH + "InConstraintComponent"
    assert issues["score"]["component"] == SH + "InConstraintComponent"
    assert issues["score"]["value"] == scalar("decimal", "0.100")
    assert issues["score"]["in"][0] == scalar("decimal", "0.10")
    assert issues["sequence"]["component"] == SH + "InConstraintComponent"
    sequence_issues = [issue for issue in invalid["results"] if issue["property"] == "sequence"]
    assert {issue["value"]["$raftdb.scalar/v1"]["value"] for issue in sequence_issues} == {
        "9007199254740992", "9007199254740994",
    }
    assert all(issue["component"] == SH + "InConstraintComponent" and
               issue["in"] == [scalar("bigint", "4"), scalar("bigint", "9007199254740993")]
               for issue in sequence_issues)
    assert issues["sequence"]["in"] == [scalar("bigint", "4"), scalar("bigint", "9007199254740993")]
    assert report(recorded, 10)["conforms"]

    graph = {"tenant": "A", "catalog": catalog, "version": "v1",
             "schemaRevision": applied["schemaRevision"], "dataRevision": recorded,
             "from": 10, "to": 20}
    valid = write("ontologyGraphWrite", **graph, edits=[
        ["create", "order", "in-graph-valid", {
            "label": "approved", "score": scalar("decimal", "0.10"), "sequence": scalar("bigint", "9007199254740993")
        }]
    ])["revision"]
    assert report(valid, 15)["conforms"] and not report(valid, 5)["conforms"]

    # Keep one atomic command below the 512-byte Raft payload ceiling. The
    # list violation needs only label; typed numeric write paths are checked below.
    rejected_batch = write("ontologyGraphWrite", 409, **{**graph, "dataRevision": valid, "from": 20, "to": 30},
        edits=[
            ["create", "order", "in-batch-good", {"label": "pending"}],
            ["create", "order", "in-batch-invalid-string", {"label": "blocked"}],
        ])
    assert rejected_batch["outcome"] == "rejected: ontology graph constraint"
    for key in ("in-batch-good", "in-batch-invalid-string"):
        assert request({"op": "query", "at": 25, "plan": {"op": "scan", "table": table, "key": key}})["rows"] == []
    assert report(valid, 25)["conforms"]

    for key, field, kind, value in (
        ("in-invalid-decimal-write", "score", "decimal", "0.30"),
        ("in-invalid-integer-below-write", "sequence", "bigint", "9007199254740992"),
        ("in-invalid-integer-above-write", "sequence", "bigint", "9007199254740994"),
    ):
        rejected_typed = write("ontologyGraphWrite", 409,
            **{**graph, "dataRevision": valid, "from": 30, "to": 40},
            edits=[["create", "order", key, {field: scalar(kind, value)}]])
        assert rejected_typed["outcome"] == "rejected: ontology graph constraint"
        assert request({"op": "query", "at": 35, "plan": {"op": "scan", "table": table, "key": key}})["rows"] == []
    print("PASS: typed datatype-property sh:in exact RDF terms, lexical preservation, RDF round trip, snapshots and atomic writes")

def verify_numeric_bounds(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "numeric-bounds", "version": "v1"}

    wrong_datatype = draft("numeric-wrong-datatype", "bad-datatype",
                           numeric_bounds_fixture(total_min_type=XSD + "integer"), catalog=scope["catalog"])
    assert not wrong_datatype["supported"] and "datatype must match" in wrong_datatype["diagnostic"]
    unsupported_range = draft("numeric-unsupported-range", "bad-range",
                               numeric_bounds_fixture(total_range=XSD + "double", total_min_type=XSD + "double"),
                               catalog=scope["catalog"])
    assert not unsupported_range["supported"] and "xsd:decimal or xsd:integer" in unsupported_range["diagnostic"]
    malformed = draft("numeric-malformed-decimal", "bad-lexical",
                      numeric_bounds_fixture(total_lexical="1e-1"), catalog=scope["catalog"])
    assert not malformed["supported"] and "lexical form" in malformed["diagnostic"]
    declared_datatype = draft("numeric-matching-datatype-facet", "matching-datatype",
                               numeric_bounds_fixture(declared_datatype=True), catalog=scope["catalog"])
    assert declared_datatype["supported"]
    declared_decimal = [shape for shape in declared_datatype["shapes"] if "datatype" in shape]
    assert len(declared_decimal) == 1 and declared_decimal[0]["datatype"] == XSD + "decimal"

    # Publish/adopt a typed model first so old records can be validated after
    # a later version introduces a shape.
    model_draft = draft("numeric-unconstrained-model", "v1", numeric_bounds_fixture(shapes=False),
                        catalog=scope["catalog"])
    assert model_draft["supported"]
    publish("numeric-unconstrained-model")
    schema_key = {"tenant": "A", "draft": "numeric-v1-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    schema_v1 = request({"op": "ontologySchemaPreview", **schema_key})
    write("ontologySchemaApply", **schema_key, base=schema_v1["base"])
    table_order = schema_v1["classes"]["order"]["relation"]
    fields = {prop["id"]: prop["field"] for prop in schema_v1["classes"]["order"]["properties"]}
    amount, sequence = fields["total"], fields["sequence"]

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    def raw_set(key, start, end, total, serial):
        change = {"op": "set", "table": table_order, "key": key, "from": start,
                  "value": {"tenant": "A", amount: scalar("decimal", total), sequence: scalar("bigint", serial)}}
        if end is not None:
            change["to"] = end
        return change

    constrained = numeric_bounds_fixture()
    preview = draft("numeric-constrained-model", "v2", constrained, catalog=scope["catalog"])
    assert preview["supported"] and len(preview["shapes"]) == 2
    assert all("predicate" not in shape and shape["propertyType"] in ("decimal", "bigint") for shape in preview["shapes"])
    publication = publish("numeric-constrained-model")
    exported = request({"op": "ontologyExport", **{**scope, "version": "v2"}, "format": "nquads-v1"})["document"]
    imported = draft("numeric-roundtrip", "v3", exported, "nquads-v1", catalog=scope["catalog"])
    assert imported == preview
    publish("numeric-roundtrip")

    schema_v2_key = {"tenant": "A", "draft": "numeric-v2-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_v2_key, "version": "v2"}, parts=0)
    schema_v2 = request({"op": "ontologySchemaPreview", **schema_v2_key})
    schema_revision = write("ontologySchemaApply", **schema_v2_key, base=schema_v2["base"])["schemaRevision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **{**scope, "version": "v2"},
                        "revision": revision, "at": at, "facts": "asserted"})

    # Exact inclusive decimal and wide-integer boundaries are accepted.
    boundary = write("ontologyGraphWrite", tenant="A", catalog=scope["catalog"], version="v2",
                     schemaRevision=schema_revision, dataRevision=schema_revision, **{"from": 0, "to": 10},
                     edits=[["create", "order", "order-1", {
                         "total": scalar("decimal", "0.10"), "sequence": scalar("bigint", "9007199254740993")
                     }]])["revision"]
    assert report(boundary, 5)["conforms"]

    def graph(revision, start, end):
        return {"tenant": "A", "catalog": scope["catalog"], "version": "v2",
                "schemaRevision": schema_revision, "dataRevision": revision, "from": start, "to": end}

    rejected_create = write("ontologyGraphWrite", 409, **graph(boundary, 30, 40), edits=[
        ["create", "order", "invalid-create", {"total": scalar("decimal", "10.0001"),
                                                   "sequence": scalar("bigint", "9007199254740994")}]
    ])
    assert rejected_create["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 35, "plan": {"op": "scan", "table": table_order,
                                                        "key": "invalid-create"}})["rows"] == []

    rejected_correction = write("ontologyGraphWrite", 409, **graph(boundary, 10, 20), edits=[
        ["correct", "order", "order-1", {"total": scalar("decimal", "0.0999"),
                                          "sequence": scalar("bigint", "9007199254740992")}]
    ])
    assert rejected_correction["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected_correction["revision"], 15)["conforms"]

    # Model rows written before the shape was published remain readable and
    # validation is pinned independently by effective and recording time.
    below = write("secWrite", changes=[raw_set("order-1", 10, 20, "0.0999", "9007199254740992")])["revision"]
    low_report = report(below, 10)
    assert not low_report["conforms"]
    assert {issue["component"] for issue in low_report["results"]} == {
        SH + "MinInclusiveConstraintComponent"
    }
    assert {issue["value"]["$raftdb.scalar/v1"]["value"] for issue in low_report["results"]} == {
        "0.0999", "9007199254740992"
    }
    assert report(below, 5)["conforms"] and report(below, 20)["conforms"]
    assert report(boundary, 10)["conforms"]
    at_low = report(below, 10)
    assert at_low["checked"] == 2, ("numeric shape/focus checks", at_low)
    assert low_report["publicationRevision"] == publication, (low_report["publicationRevision"], publication)

    above = write("secWrite", changes=[raw_set("order-1", 20, 30, "10.0001", "9007199254740996")])["revision"]
    high_report = report(above, 20)
    assert not high_report["conforms"]
    assert {issue["component"] for issue in high_report["results"]} == {
        SH + "MaxInclusiveConstraintComponent"
    }
    assert {issue["value"]["$raftdb.scalar/v1"]["value"] for issue in high_report["results"]} == {
        "10.0001", "9007199254740996"
    }
    assert report(above, 30)["conforms"] and report(below, 20)["conforms"]

    # A corrected interval at the maximum endpoints passes, while prior
    # recording revisions preserve the failing values.
    corrected = write("ontologyGraphWrite", **graph(above, 10, 20), edits=[
        ["correct", "order", "order-1", {"total": scalar("decimal", "10.00"),
                                          "sequence": scalar("bigint", "9007199254740995")}]
    ])["revision"]
    assert report(corrected, 10)["conforms"] and report(corrected, 5)["conforms"]
    assert not report(corrected, 20)["conforms"] and report(corrected, 30)["conforms"]
    assert not report(below, 10)["conforms"]
    print("PASS: exact SHACL numeric bounds, RDF roundtrip, pinned temporal snapshots, and atomic write rollback/correction")


def string_length_fixture(*, shapes=True, minimum="2", maximum="4", min_type=XSD + "integer",
                          max_type=XSD + "integer", property_range=XSD + "string", pattern=None,
                          pattern_flags=None, pattern_language=False):
    model = {"@id": MODEL, "@graph": [
        {"@id": BASE + "order", "@type": [OWL + "Class"]},
        {"@id": BASE + "note", "@type": [OWL + "DatatypeProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(property_range)]},
    ]}
    if not shapes:
        return [model]
    shape = {"@id": "_:note-length", "@type": [SH + "PropertyShape"], SH + "path": [ref(BASE + "note")],
             SH + "minLength": [literal(minimum, min_type)], SH + "maxLength": [literal(maximum, max_type)]}
    if pattern is not None:
        shape[SH + "pattern"] = [({"@value": pattern, "@language": "en"} if pattern_language
                                  else literal(pattern, XSD + "string"))]
    if pattern_flags is not None:
        shape[SH + "flags"] = [literal(pattern_flags, XSD + "string")]
    return [model, {"@id": SHAPES, "@graph": [
        {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:note-length")]}, shape,
    ]}]


def verify_datatype_equals(request, write, draft, publish):
    catalog = "datatype-property-equals"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}

    def fixture(*, shapes=True, total_range=XSD + "decimal", cross_focus=False):
        model = {"@id": MODEL, "@graph": [
            {"@id": BASE + "invoice", "@type": [OWL + "Class"]},
            {"@id": BASE + "subtotal", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "decimal")]},
            {"@id": BASE + "total", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(total_range)]},
            {"@id": BASE + "sequence", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "integer")]},
            {"@id": BASE + "sequence-copy", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "integer")]},
            {"@id": BASE + "memo", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "memo-copy", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "string")]},
            *([{"@id": BASE + "supplier", "@type": [OWL + "Class"]},
               {"@id": BASE + "supplier-total", "@type": [OWL + "DatatypeProperty"],
                RDFS + "domain": [ref(BASE + "supplier")], RDFS + "range": [ref(XSD + "decimal")]}]
              if cross_focus else []),
        ]}
        if not shapes:
            return [model]
        return [model, {"@id": SHAPES, "@graph": [
            {"@id": BASE + "invoice-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "invoice")],
             SH + "property": [ref("_:subtotal-equals"), ref("_:sequence-equals"), ref("_:memo-equals")]},
            {"@id": "_:subtotal-equals", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "subtotal")], SH + "datatype": [ref(XSD + "decimal")],
             SH + "equals": [ref(BASE + ("supplier-total" if cross_focus else "total"))]},
            {"@id": "_:sequence-equals", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "sequence")], SH + "datatype": [ref(XSD + "integer")],
             SH + "equals": [ref(BASE + "sequence-copy")]},
            {"@id": "_:memo-equals", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "memo")], SH + "datatype": [ref(XSD + "string")],
             SH + "equals": [ref(BASE + "memo-copy")]},
        ]}]

    preview = draft("datatype-equals", "v1", fixture(), catalog=catalog)
    assert preview["supported"], preview
    shapes = {shape["property"]: shape for shape in preview["shapes"]}
    assert shapes["subtotal"]["equalsProperty"] == "total"
    assert shapes["sequence"]["equalsProperty"] == "sequence-copy"
    assert shapes["memo"]["equalsProperty"] == "memo-copy"
    publish("datatype-equals")
    exported = request({"op": "ontologyExport", "tenant": "A", "catalog": catalog,
                        "version": "v1", "format": "nquads-v1"})["document"]
    roundtrip = draft("datatype-equals-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip == preview

    mismatched_range = draft("datatype-equals-range-mismatch", "bad-range",
                             fixture(total_range=XSD + "integer"), catalog=catalog)
    assert not mismatched_range["supported"], "SHACL datatype-property sh:equals must reject different XSD ranges"
    cross_focus = draft("datatype-equals-cross-focus", "bad-focus",
                        fixture(cross_focus=True), catalog=catalog)
    assert not cross_focus["supported"] and "share the focus class" in cross_focus["diagnostic"], cross_focus

    schema_key = {"tenant": "A", "draft": "datatype-equals-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    applied = write("ontologySchemaApply", **schema_key, base=plan["base"])
    invoice = plan["classes"]["invoice"]
    table = invoice["relation"]
    fields = {prop["id"]: prop["field"] for prop in invoice["properties"]}

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    def legacy_row(key, start, end, subtotal=None, total=None, sequence=None, sequence_copy=None,
                   memo=None, memo_copy=None):
        value = {"tenant": "A"}
        for property_id, value_ in (("subtotal", subtotal), ("total", total)):
            if value_ is not None:
                value[fields[property_id]] = scalar("decimal", value_)
        for property_id, value_ in (("sequence", sequence), ("sequence-copy", sequence_copy)):
            if value_ is not None:
                value[fields[property_id]] = scalar("bigint", value_)
        for property_id, value_ in (("memo", memo), ("memo-copy", memo_copy)):
            if value_ is not None:
                value[fields[property_id]] = value_
        return {"op": "set", "table": table, "key": key, "from": start, "to": end, "value": value}

    baseline = 0
    # Keep each setup command below the 512-byte replicated-command ceiling.
    for change in (
        legacy_row("equals-temporal", 0, 10, "3.5", "3.50", memo="review", memo_copy="review "),
        legacy_row("equals-temporal", 10, 20, "4.00", "4.00", memo="approved", memo_copy="approved"),
        legacy_row("equals-one-sided", 0, 10, "1.0"),
        legacy_row("equals-empty", 0, 20),
        legacy_row("equals-wide-integer", 0, 20, sequence="9007199254740993",
                   sequence_copy="9007199254740993"),
        legacy_row("equals-wide-unequal", 0, 10, sequence="9007199254740992",
                   sequence_copy="9007199254740993"),
    ):
        baseline = write("secWrite", changes=[change])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": catalog,
                        "version": "v1", "revision": revision, "at": at, "facts": "asserted"})

    mismatch = report(baseline, 5)
    assert not mismatch["conforms"]
    issues = [item for item in mismatch["results"] if item["component"] == SH + "EqualsConstraintComponent"]
    assert len(issues) == 7, issues
    decimal_terms = {item["value"]["$raftdb.scalar/v1"]["value"] for item in issues
                     if item["property"] == "subtotal" and item["focus"] == "equals-temporal"}
    assert decimal_terms == {"3.5", "3.50"}
    string_terms = {item["value"] for item in issues
                    if item["property"] == "memo" and item["focus"] == "equals-temporal"}
    assert string_terms == {"review", "review "}
    assert any(item["focus"] == "equals-one-sided" and item["property"] == "subtotal" for item in issues)
    wide_integer_terms = {item["value"]["$raftdb.scalar/v1"]["value"] for item in issues
                          if item["focus"] == "equals-wide-unequal"}
    assert wide_integer_terms == {"9007199254740992", "9007199254740993"}, wide_integer_terms
    assert report(baseline, 15)["conforms"], "Adjacent half-open segment with equal values must conform"
    assert report(baseline, 20)["conforms"], "Missing optional pairs must not fail sh:equals"

    graph = {"tenant": "A", "catalog": catalog, "version": "v1",
             "schemaRevision": applied["schemaRevision"], "dataRevision": baseline,
             "from": 20, "to": 30}
    valid = write("ontologyGraphWrite", **graph, edits=[
        ["create", "invoice", "equals-valid-write", {
            "subtotal": scalar("decimal", "1.00"), "total": scalar("decimal", "1.00"),
            "memo": "same text", "memo-copy": "same text",
        }]
    ])["revision"]
    assert report(valid, 25)["conforms"]
    rejected = write("ontologyGraphWrite", 409, **{**graph, "dataRevision": valid, "from": 30, "to": 40},
        edits=[["create", "invoice", "equals-atomic-rejected", {
            "subtotal": scalar("decimal", "3.5"), "total": scalar("decimal", "3.50"),
        }]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 35, "plan": {"op": "scan", "table": table,
                                                        "key": "equals-atomic-rejected"}})["rows"] == []
    integer_rejected = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": valid, "from": 40, "to": 50},
        edits=[["create", "invoice", "equals-wide-integer-rejected", {
            "sequence": scalar("bigint", "9007199254740992"),
            "sequence-copy": scalar("bigint", "9007199254740993"),
        }]])
    assert integer_rejected["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 45, "plan": {"op": "scan", "table": table,
                                                        "key": "equals-wide-integer-rejected"}})["rows"] == []
    string_rejected = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": integer_rejected["revision"], "from": 50, "to": 60},
        edits=[["create", "invoice", "equals-string-rejected", {
            "memo": "same text", "memo-copy": "same text ",
        }]])
    assert string_rejected["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 55, "plan": {"op": "scan", "table": table,
                                                        "key": "equals-string-rejected"}})["rows"] == []
    assert report(string_rejected["revision"], 55)["conforms"]
    print("PASS: typed-property sh:equals xsd:string/decimal/integer exact terms, cross-focus/range rejection, RDF round trip, snapshots and atomic writes")


def verify_datatype_less_than(request, write, draft, publish):
    catalog = "datatype-property-less-than"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}

    def fixture(*, total_range=XSD + "decimal", sequence_limit_range=XSD + "integer",
                sequence_limit_domain=BASE + "invoice"):
        model = {"@id": MODEL, "@graph": [
            {"@id": BASE + "invoice", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplier", "@type": [OWL + "Class"]},
            {"@id": BASE + "subtotal", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "decimal")]},
            {"@id": BASE + "total", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(total_range)]},
            {"@id": BASE + "sequence", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "invoice")], RDFS + "range": [ref(XSD + "integer")]},
            {"@id": BASE + "sequence-limit", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(sequence_limit_domain)], RDFS + "range": [ref(sequence_limit_range)]},
        ]}
        return [model, {"@id": SHAPES, "@graph": [
            {"@id": BASE + "invoice-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "invoice")],
             SH + "property": [ref("_:subtotal-less"), ref("_:sequence-less")]},
            {"@id": "_:subtotal-less", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "subtotal")], SH + "datatype": [ref(XSD + "decimal")],
             SH + "lessThan": [ref(BASE + "total")]},
            {"@id": "_:sequence-less", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "sequence")], SH + "datatype": [ref(XSD + "integer")],
             SH + "lessThanOrEquals": [ref(BASE + "sequence-limit")]},
        ]}]

    preview = draft("datatype-less-than", "v1", fixture(), catalog=catalog)
    assert preview["supported"], preview
    shapes = {shape["property"]: shape for shape in preview["shapes"]}
    assert shapes["subtotal"]["lessThanProperty"] == "total"
    assert shapes["sequence"]["lessThanOrEqualsProperty"] == "sequence-limit"
    publish("datatype-less-than")
    exported = request({"op": "ontologyExport", "tenant": "A", "catalog": catalog,
                        "version": "v1", "format": "nquads-v1"})["document"]
    roundtrip = draft("datatype-less-than-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip == preview

    mismatch = draft("datatype-less-than-mismatch", "bad-range",
                     fixture(total_range=XSD + "integer"), catalog=catalog)
    assert not mismatch["supported"], "SHACL datatype-property sh:lessThan must reject mixed XSD ranges"
    le_range_mismatch = draft("datatype-less-equal-range-mismatch", "bad-le-range",
                              fixture(sequence_limit_range=XSD + "decimal"), catalog=catalog)
    assert not le_range_mismatch["supported"], "SHACL sh:lessThanOrEquals must reject mixed XSD ranges"
    le_focus_mismatch = draft("datatype-less-equal-focus-mismatch", "bad-le-focus",
                              fixture(sequence_limit_domain=BASE + "supplier"), catalog=catalog)
    assert not le_focus_mismatch["supported"], "SHACL sh:lessThanOrEquals must reject cross-focus properties"

    schema_key = {"tenant": "A", "draft": "datatype-less-than-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    applied = write("ontologySchemaApply", **schema_key, base=plan["base"])
    invoice = plan["classes"]["invoice"]
    table = invoice["relation"]
    fields = {prop["id"]: prop["field"] for prop in invoice["properties"]}

    def scalar(kind, value):
        return {"$raftdb.scalar/v1": {"type": kind, "value": value}}

    def legacy_row(key, start, end, values):
        row = {"tenant": "A"}
        for property_id, value in values.items():
            kind = "decimal" if property_id in ("subtotal", "total") else "bigint"
            row[fields[property_id]] = scalar(kind, value)
        return {"op": "set", "table": table, "key": key, "from": start, "to": end, "value": row}

    baseline = 0
    # Keep each setup command below the 512-byte replicated-command ceiling.
    for change in (
        legacy_row("less-decimal-equal", 0, 10, {"subtotal": "1.20", "total": "1.200"}),
        legacy_row("less-decimal-valid", 10, 20, {"subtotal": "1.20", "total": "2.0"}),
        legacy_row("less-decimal-right-missing", 0, 10, {"subtotal": "2.0"}),
        legacy_row("less-wide-integer-reverse", 0, 10,
                   {"sequence": "9007199254740993", "sequence-limit": "9007199254740992"}),
        legacy_row("less-wide-integer-right-missing", 0, 10, {"sequence": "1"}),
        legacy_row("less-wide-integer-valid", 10, 20,
                   {"sequence": "9007199254740992", "sequence-limit": "9007199254740993"}),
        legacy_row("less-wide-integer-equal", 20, 30,
                   {"sequence": "9007199254740993", "sequence-limit": "9007199254740993"}),
    ):
        baseline = write("secWrite", changes=[change])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", "tenant": "A", "catalog": catalog,
                        "version": "v1", "revision": revision, "at": at, "facts": "asserted"})

    result = report(baseline, 5)
    issues = [item for item in result["results"] if item["component"] == SH + "LessThanConstraintComponent"]
    le_issues = [item for item in result["results"] if item["component"] == SH + "LessThanOrEqualsConstraintComponent"]
    assert not result["conforms"] and len(issues) == 2 and len(le_issues) == 2, (issues, le_issues)
    assert {item["focus"] for item in issues} == {"less-decimal-equal", "less-decimal-right-missing"}
    assert {item["focus"] for item in le_issues} == {
        "less-wide-integer-reverse", "less-wide-integer-right-missing",
    }
    assert report(baseline, 15)["conforms"], "Decimal scale and adjacent wide integers compare numerically"
    assert report(baseline, 20)["conforms"], "Numeric lessThanOrEquals accepts an exact wide-integer tie"
    assert report(baseline, 30)["checked"] == 0, "Half-open intervals exclude their end"

    graph = {"tenant": "A", "catalog": catalog, "version": "v1",
             "schemaRevision": applied["schemaRevision"], "dataRevision": baseline,
             "from": 20, "to": 30}
    valid = write("ontologyGraphWrite", **graph, edits=[
        ["create", "invoice", "less-valid-decimal", {
            "subtotal": scalar("decimal", "1.0"), "total": scalar("decimal", "2.0"),
        }]
    ])["revision"]
    rejected = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": valid, "from": 30, "to": 40},
        edits=[["create", "invoice", "less-rejected-decimal", {
            "subtotal": scalar("decimal", "2.0"), "total": scalar("decimal", "2.00"),
        }]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 35, "plan": {"op": "scan", "table": table,
                                                        "key": "less-rejected-decimal"}})["rows"] == []

    int_valid = write("ontologyGraphWrite", **{**graph, "dataRevision": valid, "from": 40, "to": 50},
        edits=[["create", "invoice", "less-valid-wide-integer", {
            "sequence": scalar("bigint", "9007199254740993"),
            "sequence-limit": scalar("bigint", "9007199254740993"),
        }]])["revision"]
    int_rejected = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": int_valid, "from": 50, "to": 60},
        edits=[["create", "invoice", "less-rejected-wide-integer", {
            "sequence": scalar("bigint", "9007199254740993"),
            "sequence-limit": scalar("bigint", "9007199254740992"),
        }]])
    assert int_rejected["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 55, "plan": {"op": "scan", "table": table,
                                                        "key": "less-rejected-wide-integer"}})["rows"] == []
    int_missing = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": int_valid, "from": 60, "to": 70},
        edits=[["create", "invoice", "less-missing-wide-integer", {
            "sequence": scalar("bigint", "9007199254740993"),
        }]])
    assert int_missing["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 65, "plan": {"op": "scan", "table": table,
                                                        "key": "less-missing-wide-integer"}})["rows"] == []
    print("PASS: typed-property sh:lessThan and sh:lessThanOrEquals exact numeric comparisons, snapshots and atomic writes")


def verify_string_lengths(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "string-length", "version": "v1"}
    invalid_cases = [
        ("string-length-negative", string_length_fixture(minimum="-1"), "from 0 through 4096"),
        ("string-length-too-large", string_length_fixture(maximum="4097"), "from 0 through 4096"),
        ("string-length-wrong-datatype", string_length_fixture(min_type=XSD + "decimal"), "xsd:integer"),
        ("string-length-wrong-range", string_length_fixture(property_range=XSD + "decimal"), "string length bounds"),
        ("string-length-unsupported-pattern", string_length_fixture(pattern="(abc)"), "groups"),
        ("string-length-unsupported-flags", string_length_fixture(pattern="A", pattern_flags="i"), "sh:flags"),
        ("string-length-language-pattern", string_length_fixture(pattern="A", pattern_language=True),
         "without a language tag"),
        ("string-length-oversized-pattern", string_length_fixture(pattern="A" * 129), "128 UTF-8 bytes"),
    ]
    for name, document, diagnostic in invalid_cases:
        preview = draft(name, "unused", document, catalog=scope["catalog"])
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    unshaped = draft("string-length-unconstrained", "v1", string_length_fixture(shapes=False),
                     catalog=scope["catalog"])
    assert unshaped["supported"]
    publish("string-length-unconstrained")
    schema_v1_key = {"tenant": "A", "draft": "string-length-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema_v1_key}, parts=0)
    schema_v1 = request({"op": "ontologySchemaPreview", **schema_v1_key})
    write("ontologySchemaApply", **schema_v1_key, base=schema_v1["base"])
    table = schema_v1["classes"]["order"]["relation"]
    note = next(prop["field"] for prop in schema_v1["classes"]["order"]["properties"]
                if prop["id"] == "note")
    seed = write("secWrite", changes=[{"op": "set", "table": table, "key": "order-1", "from": 0, "to": 30,
                                       "value": {"tenant": "A", note: "é"}}])["revision"]

    constrained = string_length_fixture()
    preview = draft("string-length-constrained", "v2", constrained, catalog=scope["catalog"])
    assert preview["supported"] and len(preview["shapes"]) == 1
    shape = preview["shapes"][0]
    assert shape["propertyType"] == "string" and shape["minLength"] == 2 and shape["maxLength"] == 4
    publication = publish("string-length-constrained")
    exported = request({"op": "ontologyExport", **{**scope, "version": "v2"}, "format": "nquads-v1"})["document"]
    imported = draft("string-length-roundtrip", "v3", exported, "nquads-v1", catalog=scope["catalog"])
    assert imported == preview
    publish("string-length-roundtrip")

    schema_v2_key = {"tenant": "A", "draft": "string-length-schema-v2"}
    write("ontologySchemaDraft", **{**scope, **schema_v2_key, "version": "v2"}, parts=0)
    schema_v2 = request({"op": "ontologySchemaPreview", **schema_v2_key})
    schema_revision = write("ontologySchemaApply", **schema_v2_key, base=schema_v2["base"])["schemaRevision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **{**scope, "version": "v2"},
                        "revision": revision, "at": at, "facts": "asserted"})

    below = report(schema_revision, 5)
    assert not below["conforms"] and below["results"][0]["component"] == SH + "MinLengthConstraintComponent"
    assert below["results"][0]["length"] == 1 and below["results"][0]["minLength"] == 2
    valid = write("secWrite", changes=[{"op": "set", "table": table, "key": "order-1", "from": 10,
                                         "to": 20, "value": {"tenant": "A", note: "é🙂"}}])["revision"]
    assert report(valid, 10)["conforms"]
    assert not report(valid, 5)["conforms"] and report(schema_revision, 10)["results"][0]["length"] == 1
    assert not report(valid, 20)["conforms"]  # Half-open correction end exposes the older short value.

    above = write("secWrite", changes=[{"op": "set", "table": table, "key": "order-1", "from": 20,
                                         "to": 30, "value": {"tenant": "A", note: "éabc🙂"}}])["revision"]
    high = report(above, 20)
    assert not high["conforms"] and high["results"][0]["component"] == SH + "MaxLengthConstraintComponent"
    assert high["results"][0]["length"] == 5 and high["results"][0]["maxLength"] == 4
    assert report(above, 30)["checked"] == 0 and report(valid, 20)["results"][0]["length"] == 1

    graph = {"tenant": "A", "catalog": scope["catalog"], "version": "v2", "schemaRevision": schema_revision,
             "dataRevision": above, "from": 10, "to": 20}
    rejected = write("ontologyGraphWrite", 409, **graph,
                     edits=[["correct", "order", "order-1", {"note": "é"}]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 10)["conforms"]

    corrected = write("ontologyGraphWrite", **graph,
                       edits=[["correct", "order", "order-1", {"note": "abc🙂"}]])["revision"]
    assert report(corrected, 10)["conforms"] and not report(corrected, 20)["conforms"]
    assert report(above, 10)["conforms"] and not report(above, 20)["conforms"]
    assert report(valid, 10)["conforms"] and report(valid, 20)["results"][0]["length"] == 1
    print("PASS: SHACL string min/max code-point bounds, RDF roundtrip, pinned temporal snapshots and atomic correction")


def verify_string_patterns(request, write, draft, publish):
    catalog = "string-pattern"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}

    def fixture(*, shapes=True, identifier_pattern="[A-Z]+-?[0-9]*", symbol_pattern="^.$",
                flags=None, language=False):
        model = {"@id": MODEL, "@graph": [
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "note", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "symbol", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]},
        ]}
        if not shapes:
            return [model]
        note = {"@id": "_:note-pattern", "@type": [SH + "PropertyShape"],
                SH + "path": [ref(BASE + "note")],
                SH + "pattern": [({"@value": identifier_pattern, "@language": "en"} if language
                                  else literal(identifier_pattern, XSD + "string"))]}
        if flags is not None:
            note[SH + "flags"] = [literal(flags, XSD + "string")]
        symbol = {"@id": "_:symbol-pattern", "@type": [SH + "PropertyShape"],
                  SH + "path": [ref(BASE + "symbol")],
                  SH + "pattern": [literal(symbol_pattern, XSD + "string")]}
        return [model, {"@id": SHAPES, "@graph": [
            {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")],
             SH + "property": [ref("_:note-pattern"), ref("_:symbol-pattern")]},
            note, symbol,
        ]}]

    def relationship_pattern_fixture():
        model = {"@id": MODEL, "@graph": [
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplier", "@type": [OWL + "Class"]},
            {"@id": BASE + "supplied-by", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")]},
        ]}
        return [model, {"@id": SHAPES, "@graph": [
            {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:edge-pattern")]},
            {"@id": "_:edge-pattern", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "supplied-by")],
             SH + "pattern": [literal("^x$", XSD + "string")]},
        ]}]

    compound_path = fixture()
    compound_shape_graph = compound_path[1]["@graph"]
    compound_shape_graph[1][SH + "path"] = [ref("_:compound-path-head")]
    compound_shape_graph.extend([
        {"@id": "_:compound-path-head", RDF + "first": [ref(BASE + "note")],
         RDF + "rest": [ref("_:compound-path-tail")]},
        {"@id": "_:compound-path-tail", RDF + "first": [ref(BASE + "symbol")],
         RDF + "rest": [ref(RDF + "nil")]},
    ])

    invalid_cases = [
        ("pattern-groups", fixture(identifier_pattern="(AB)"), "groups"),
        ("pattern-alternation", fixture(identifier_pattern="^AB|CD$"), "alternation"),
        ("pattern-counted-repeat", fixture(identifier_pattern="^[A-Z]{2}$"), "counted repetitions"),
        ("pattern-class-escape", fixture(identifier_pattern=r"^[\d]+$"), "character classes"),
        ("pattern-non-ascii-syntax", fixture(identifier_pattern="^[é]+$"), "printable ASCII"),
        ("pattern-compound-path", compound_path, "SHACL path"),
        ("pattern-nested-class", fixture(identifier_pattern="^[a-z-[aeiou]]+$"), "Nested character classes"),
        ("pattern-relationship", relationship_pattern_fixture(), "adopted xsd:string properties"),
        ("pattern-flags", fixture(flags="i"), "sh:flags"),
        ("pattern-language", fixture(language=True), "without a language tag"),
        ("pattern-too-long", fixture(identifier_pattern="A" * 129), "128 UTF-8 bytes"),
    ]
    for name, document, diagnostic in invalid_cases:
        preview = draft(name, "unused", document, catalog=catalog)
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    boundary = draft("pattern-128-boundary", "unused", fixture(identifier_pattern="A" * 128), catalog=catalog)
    assert boundary["supported"], boundary

    draft("pattern-v1", "v1", fixture(shapes=False), catalog=catalog)
    publish("pattern-v1")
    schema_v1_key = {"tenant": "A", "draft": "pattern-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema_v1_key}, parts=0)
    schema_v1 = request({"op": "ontologySchemaPreview", **schema_v1_key})
    write("ontologySchemaApply", **schema_v1_key, base=schema_v1["base"])
    table = schema_v1["classes"]["order"]["relation"]
    fields_v1 = {prop["id"]: prop["field"] for prop in schema_v1["classes"]["order"]["properties"]}
    seed = write("secWrite", changes=[{"op": "set", "table": table, "key": "pattern-order-1",
                                       "from": 0, "to": 30,
                                       "value": {"tenant": "A", fields_v1["note"]: "bad",
                                                 fields_v1["symbol"]: "🙂"}}])["revision"]

    preview = draft("pattern-v2", "v2", fixture(), catalog=catalog)
    assert preview["supported"] and len(preview["shapes"]) == 2, preview
    shapes = {shape["property"]: shape for shape in preview["shapes"]}
    assert shapes["note"]["pattern"] == "[A-Z]+-?[0-9]*"
    assert shapes["symbol"]["pattern"] == "^.$"
    publish("pattern-v2")
    exported = request({"op": "ontologyExport", "tenant": "A", "catalog": catalog,
                        "version": "v2", "format": "nquads-v1"})["document"]
    roundtrip = draft("pattern-v2-roundtrip", "v3", exported, "nquads-v1", catalog=catalog)
    assert roundtrip == preview
    publish("pattern-v2-roundtrip")

    schema_v2_key = {"tenant": "A", "draft": "pattern-schema-v2"}
    write("ontologySchemaDraft", **{**scope, **schema_v2_key, "version": "v2"}, parts=0)
    schema_v2 = request({"op": "ontologySchemaPreview", **schema_v2_key})
    schema_revision = write("ontologySchemaApply", **schema_v2_key, base=schema_v2["base"])["schemaRevision"]
    table = schema_v2["classes"]["order"]["relation"]
    fields = {prop["id"]: prop["field"] for prop in schema_v2["classes"]["order"]["properties"]}

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **{**scope, "version": "v2"},
                        "revision": revision, "at": at, "facts": "asserted"})

    old = report(schema_revision, 5)
    assert not old["conforms"]
    pattern_issues = [issue for issue in old["results"] if issue["component"] == SH + "PatternConstraintComponent"]
    assert len(pattern_issues) == 1 and pattern_issues[0]["property"] == "note"
    assert pattern_issues[0]["pattern"] == "[A-Z]+-?[0-9]*"
    assert report(schema_revision, 5)["results"] == old["results"]

    valid = write("secWrite", changes=[{"op": "set", "table": table, "key": "pattern-order-1",
                                        "from": 10, "to": 20,
                                        "value": {"tenant": "A", fields["note"]: "prefixAB-12suffix",
                                                  fields["symbol"]: "🙂"}}])["revision"]
    assert report(valid, 10)["conforms"] and report(valid, 5)["results"][0]["component"] == SH + "PatternConstraintComponent"
    assert report(valid, 20)["results"][0]["component"] == SH + "PatternConstraintComponent"

    graph = {"tenant": "A", "catalog": catalog, "version": "v2", "schemaRevision": schema_revision,
             "dataRevision": valid, "from": 10, "to": 20}
    rejected = write("ontologyGraphWrite", 409, **graph,
                     edits=[["correct", "order", "pattern-order-1",
                             {"note": "prefixab-12suffix", "symbol": "🙂"}]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 15)["conforms"]

    corrected = write("ontologyGraphWrite", **graph,
                      edits=[["correct", "order", "pattern-order-1",
                              {"note": "prefixCD34suffix", "symbol": "🙂"}]])["revision"]
    assert report(corrected, 15)["conforms"]
    assert report(corrected, 5)["results"][0]["component"] == SH + "PatternConstraintComponent"
    assert report(corrected, 20)["results"][0]["component"] == SH + "PatternConstraintComponent"
    assert report(valid, 15)["conforms"] and report(schema_revision, 15)["results"][0]["component"] == SH + "PatternConstraintComponent"
    quantifier_catalog = "string-pattern-quantifiers"
    quantifier_scope = {"tenant": "A", "catalog": quantifier_catalog, "version": "v1"}
    quantifier_pattern = "^[A-Z]+-?[0-9]*$"
    quantifier_preview = draft("pattern-quantifiers", "v1",
                               fixture(identifier_pattern=quantifier_pattern),
                               catalog=quantifier_catalog)
    assert quantifier_preview["supported"], quantifier_preview
    publish("pattern-quantifiers")
    quantifier_schema_key = {"tenant": "A", "draft": "pattern-quantifier-schema"}
    write("ontologySchemaDraft", **{**quantifier_scope, **quantifier_schema_key}, parts=0)
    quantifier_plan = request({"op": "ontologySchemaPreview", **quantifier_schema_key})
    quantifier_schema = write("ontologySchemaApply", **quantifier_schema_key,
                              base=quantifier_plan["base"])
    quantifier_revision = quantifier_schema["schemaRevision"]

    def quantifier_report(revision, at=5):
        return request({"op": "ontologyValidateSnapshot", **quantifier_scope,
                        "revision": revision, "at": at, "facts": "asserted"})

    def quantifier_write(key, note, expected=200):
        nonlocal quantifier_revision
        receipt = write("ontologyGraphWrite", expected, tenant="A", catalog=quantifier_catalog,
                        version="v1", schemaRevision=quantifier_schema["schemaRevision"],
                        dataRevision=quantifier_revision, **{"from": 0, "to": 20},
                        edits=[["create", "order", key, {"note": note, "symbol": "🙂"}]])
        if expected == 200:
            quantifier_revision = receipt["revision"]
            assert quantifier_report(quantifier_revision)["conforms"], (key, note)
        else:
            assert receipt["outcome"] == "rejected: ontology graph constraint"
            assert quantifier_report(receipt["revision"])["conforms"]

    for key, value in [("zero-digits", "AB"), ("one-hyphen", "A-7"),
                       ("many-repetitions", "ABC123"), ("optional-hyphen", "ABC-123")]:
        quantifier_write(key, value)
    for key, value in [("missing-plus", "7"), ("invalid-suffix", "ABCx123"),
                       ("repeated-optional", "ABC--123")]:
        quantifier_write(key, value, 409)

    print("PASS: SHACL string pattern unanchored search, anchored ?, * and + semantics, syntax rejection, Unicode "
          "roundtrip, temporal snapshots and atomic writes")


def in_constraint_fixture(values=None, *, literal_value=False, blank_value=False, cycle=False, extra_graph=False):
    values = [BASE + "supplier-a", BASE + "supplier-b"] if values is None else values
    cells = [f"_:in-{index}" for index in range(len(values))]
    model = {"@id": MODEL, "@graph": [
        {"@id": BASE + "order", "@type": [OWL + "Class"]},
        {"@id": BASE + "supplier", "@type": [OWL + "Class"]},
        {"@id": BASE + "link", "@type": [OWL + "ObjectProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "supplier")]},
    ]}
    members = []
    for index, cell in enumerate(cells):
        item = literal(values[index]) if literal_value and index == 0 else \
               ref("_:allowed-blank") if blank_value and index == 0 else ref(values[index])
        tail = cells[index + 1] if index + 1 < len(cells) else "http://www.w3.org/1999/02/22-rdf-syntax-ns#nil"
        if cycle and index + 1 == len(cells):
            tail = cells[0]
        members.append({"@id": cell, "http://www.w3.org/1999/02/22-rdf-syntax-ns#first": [item],
                        "http://www.w3.org/1999/02/22-rdf-syntax-ns#rest": [ref(tail)]})
    shape = {"@id": "_:in-shape", "@type": [SH + "PropertyShape"], SH + "path": [ref(BASE + "link")],
             SH + "in": [ref(cells[0] if cells else "http://www.w3.org/1999/02/22-rdf-syntax-ns#nil")]}
    shapes = {"@id": SHAPES, "@graph": [
        {"@id": BASE + "order-shape", "@type": [SH + "NodeShape"], SH + "targetClass": [ref(BASE + "order")],
         SH + "property": [ref("_:in-shape")]}, shape, *members,
    ]}
    if extra_graph:
        shapes["@graph"].remove(members[0])
        return [model, shapes, {"@id": BASE + "other-shapes", "@graph": [members[0]]}]
    return [model, shapes]


def verify_in_constraint(request, write, draft, publish):
    scope = {"tenant": "A", "catalog": "in-links", "version": "v1"}
    for name, document, diagnostic in [
        ("in-literal", in_constraint_fixture(literal_value=True), "named IRIs"),
        ("in-blank", in_constraint_fixture(blank_value=True), "Blank RDF identifiers"),
        ("in-cycle", in_constraint_fixture(cycle=True), "Cyclic SHACL RDF list"),
        ("in-cross-graph", in_constraint_fixture(extra_graph=True), "property shape graph"),
    ]:
        preview = draft(name, "unused", document, catalog=scope["catalog"])
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"
    empty = draft("in-empty", "unused", in_constraint_fixture(values=[]), catalog=scope["catalog"])
    assert empty["supported"] and empty["shapes"][0]["allowedValues"] == []
    too_many = draft("in-too-many", "unused", in_constraint_fixture([BASE + f"s{i}" for i in range(65)]),
                     catalog=scope["catalog"])
    assert not too_many["supported"] and "exceeds 64 values" in too_many["diagnostic"]

    preview = draft("in-main", "v1", in_constraint_fixture(), catalog=scope["catalog"])
    assert preview["supported"] and preview["shapes"][0]["allowedValues"] == [BASE + "supplier-a", BASE + "supplier-b"]
    publish("in-main")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    imported = draft("in-roundtrip", "v2", exported, "nquads-v1", catalog=scope["catalog"])
    assert imported["shapes"] == preview["shapes"] and imported["definition"] == preview["definition"]

    schema_key = {"tenant": "A", "draft": "in-schema"}
    write("ontologySchemaDraft", **{**scope, **schema_key}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema_key})
    schema_revision = write("ontologySchemaApply", **schema_key, base=plan["base"])["schemaRevision"]
    baseline = write("ontologyGraphWrite", tenant="A", catalog=scope["catalog"], version="v1",
                     schemaRevision=schema_revision, dataRevision=schema_revision, **{"from": 0, "to": 30},
                     edits=[["create", "order", "order-1", {}],
                            *[["create", "supplier", key, {}]
                              for key in (BASE + "supplier-a", BASE + "supplier-b", BASE + "supplier-c")]])["revision"]

    def report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at,
                        "facts": "asserted"})

    def add_edge(assertion, obj, start, end):
        return write("ontologyAssert", **{"tenant": "A", "catalog": scope["catalog"], "version": "v1",
            "assertion": assertion, "predicate": "link", "subject": "order-1", "object": obj,
            "source": "urn:in:test", "from": start, "to": end})["revision"]

    valid = add_edge("allowed-a", BASE + "supplier-a", 0, 20)
    assert report(valid, 5)["conforms"]
    exported_assertion = request({"op": "ontologyAssertions", **scope, "predicate": "link", "entity": "order-1",
                                  "direction": "outgoing", "at": 5, "revision": valid,
                                  "format": "nquads-v1"})["document"]
    invalid_assertion = exported_assertion.replace(BASE + "supplier-a", BASE + "supplier-c", 1)
    raw = invalid_assertion.encode("utf-8")
    chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
    import_key = {"tenant": "A", "draft": "in-import-disallowed"}
    write("ontologyAssertionImportDraft", **{**scope, **import_key}, base=valid,
          format="nquads-v1", parts=len(chunks))
    for index, chunk in enumerate(chunks):
        write("ontologyAssertionImportPart", **import_key, index=index, hex=chunk)
    import_rejected = write("ontologyAssertionImportApply", 409, **import_key)
    assert import_rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(valid, 5)["conforms"]
    invalid = add_edge("disallowed-c", BASE + "supplier-c", 5, 20)
    failure = report(invalid, 5)
    assert not failure["conforms"] and failure["results"][0]["component"] == SH + "InConstraintComponent"
    assert failure["results"][0]["value"] == BASE + "supplier-c"
    assert report(invalid, 4)["conforms"] and report(invalid, 20)["conforms"]
    assert report(valid, 5)["conforms"]
    graph = {"tenant": "A", "catalog": scope["catalog"], "version": "v1", "schemaRevision": schema_revision,
             "dataRevision": invalid, "from": 10, "to": 15, "source": "urn:in:atomic"}
    rejected = write("ontologyGraphWrite", 409, **graph,
                     edits=[["connect", "link", "atomic-invalid", "order-1", BASE + "supplier-c"]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(rejected["revision"], 12)["results"][0]["value"] == BASE + "supplier-c"
    corrected = write("ontologyGraphWrite", **graph,
                      edits=[["disconnect", "link", "disallowed-c", "order-1", BASE + "supplier-c"],
                             ["connect", "link", "allowed-b", "order-1", BASE + "supplier-b"]])["revision"]
    assert not report(corrected, 9)["conforms"] and report(corrected, 12)["conforms"]
    assert not report(corrected, 15)["conforms"]
    assert report(corrected, 5)["results"][0]["value"] == BASE + "supplier-c"
    assert report(invalid, 12)["results"][0]["value"] == BASE + "supplier-c"
    print("PASS: SHACL sh:in named-IRI profile, RDF roundtrip, rejection cases, temporal snapshots and atomic rollback/correction")


def logical_or_fixture(include_shapes=True, *, singleton=False, nested=False, datatype=False, include_or=True):
    model = {"@id": MODEL, "@graph": [
        {"@id": BASE + "order", "@type": [OWL + "Class"]},
        {"@id": BASE + "party", "@type": [OWL + "Class"]},
        {"@id": BASE + "person", "@type": [OWL + "Class"], RDFS + "subClassOf": [ref(BASE + "party")]},
        {"@id": BASE + "organization", "@type": [OWL + "Class"], RDFS + "subClassOf": [ref(BASE + "party")]},
        {"@id": BASE + "hybrid", "@type": [OWL + "Class"],
         RDFS + "subClassOf": [ref(BASE + "person"), ref(BASE + "organization")]},
        {"@id": BASE + "customer", "@type": [OWL + "ObjectProperty"],
         RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(BASE + "party")]},
        {"@id": BASE + "customer-of", "@type": [OWL + "ObjectProperty"],
         RDFS + "domain": [ref(BASE + "party")], RDFS + "range": [ref(BASE + "order")],
         OWL + "inverseOf": [ref(BASE + "customer")]},
        *([{"@id": BASE + "code", "@type": [OWL + "DatatypeProperty"],
            RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]}]
          if datatype else []),
    ]}
    if not include_shapes:
        return [model]
    operands = ["_:or-person", "_:or-organization"][:1 if singleton else 2]
    shapes = {"@id": SHAPES, "@graph": [
        {"@id": BASE + "customer-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "order")], SH + "property": [ref("_:or-customer")]},
        {"@id": "_:or-customer", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + ("code" if datatype else "customer"))],
         **({SH + "datatype": [ref(XSD + "string")]} if datatype else {}),
         **({SH + "or": [ref("_:or-list-1")]} if include_or else {}),
         SH + "xone": [ref("_:or-list-1")]},
        {"@id": "_:or-list-1", RDF + "first": [ref(operands[0])],
         RDF + "rest": [ref("_:or-list-2" if len(operands) > 1 else RDF + "nil")]},
        *([{"@id": "_:or-list-2", RDF + "first": [ref(operands[1])], RDF + "rest": [ref(RDF + "nil")]}]
          if len(operands) > 1 else []),
        {"@id": operands[0], "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "person")]},
        *([{"@id": operands[1], "@type": [SH + "NodeShape"], SH + "class": [ref(BASE + "organization")]}]
          if len(operands) > 1 else []),
    ]}
    if nested:
        shapes["@graph"][-2][SH + "property"] = [ref("_:nested")]
        shapes["@graph"].append({"@id": "_:nested", SH + "path": [ref(BASE + "person")]})
    return [model, shapes]


def logical_or_only_fixture(**kwargs):
    document = logical_or_fixture(**kwargs)
    if len(document) > 1:
        property_shape = next(node for node in document[1]["@graph"] if node.get("@id") == "_:or-customer")
        property_shape.pop(SH + "xone", None)
    return document


def logical_and_fixture(include_shapes=True, *, singleton=False, nested=False, datatype=False,
                        mixed=False, node_shape=False, duplicate=False):
    documents = logical_or_fixture(include_shapes, singleton=singleton, nested=nested,
                                   datatype=datatype, include_or=False)
    if not include_shapes:
        return documents
    shapes = documents[1]["@graph"]
    property_shape = next(node for node in shapes if node.get("@id") == "_:or-customer")
    property_shape[SH + "and"] = property_shape.pop(SH + "xone")
    if mixed:
        property_shape[SH + "or"] = [ref("_:or-list-1")]
    if node_shape:
        shapes[0][SH + "and"] = [ref("_:or-list-1")]
    if duplicate and len(shapes) > 5:
        shapes[-1][SH + "class"] = [ref(BASE + "person")]
    return documents


def verify_logical_and(request, write, draft, publish):
    catalog = "and-classes"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    for name, document, diagnostic in [
        ("and-singleton", logical_and_fixture(singleton=True), "2 through 8"),
        ("and-nested", logical_and_fixture(nested=True), "only one named sh:class"),
        ("and-datatype", logical_and_fixture(datatype=True), "relationship PropertyShape"),
        ("and-mixed", logical_and_fixture(mixed=True), "cannot be combined"),
        ("and-node-shape", logical_and_fixture(node_shape=True), "only on a relationship PropertyShape"),
        ("and-duplicate", logical_and_fixture(duplicate=True), "class conjuncts must be distinct"),
    ]:
        preview = draft(name, "unused", document, catalog=catalog)
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    profile = logical_and_fixture()
    preview = draft("and-profile", "v1", profile, catalog=catalog)
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["predicate"] == "customer" and shape["andClasses"] == ["person", "organization"]
    publish("and-profile")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    roundtrip = draft("and-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["shapes"] == preview["shapes"] and roundtrip["definition"] == preview["definition"]

    schema = {"tenant": "A", "draft": "and-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    schema_revision = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    graph = {"tenant": "A", "catalog": catalog, "version": "v1", "schemaRevision": schema_revision,
             "from": 0, "to": 30, "source": "urn:and:test"}
    revision = schema_revision
    for class_id, key in [
        ("order", "and-order"), ("order", "and-write-order"),
        ("party", "and-zero"), ("party", "and-multi"), ("hybrid", "and-multi"),
    ]:
        receipt = write("ontologyGraphWrite", **{**graph, "dataRevision": revision},
                        edits=[["create", class_id, key, {}]])
        revision = receipt["revision"]
    graph["dataRevision"] = revision

    zero_revision = write("ontologyAssert", **{**scope, "assertion": "and-zero-legacy",
        "predicate": "customer", "subject": "and-order", "object": "and-zero",
        "source": "urn:and:test", "from": 0, "to": 30})["revision"]
    multi_revision = write("ontologyAssert", **{**scope, "assertion": "and-multi-legacy",
        "predicate": "customer", "subject": "and-write-order", "object": "and-multi",
        "source": "urn:and:test", "from": 0, "to": 30})["revision"]

    def report(at, rev=multi_revision):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": rev,
                        "at": at, "facts": "asserted"})

    initial = report(5)
    issue, = [result for result in initial["results"] if result["focus"] == "and-order" and
              result["component"] == SH + "AndConstraintComponent"]
    assert not initial["conforms"] and issue["value"] == "and-zero"
    assert issue["requiredClasses"] == ["person", "organization"] and issue["matchedClasses"] == 0
    assert not [result for result in initial["results"] if result["focus"] == "and-write-order"]

    rejected_edge = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": multi_revision, "from": 10, "to": 20},
        edits=[["connect", "customer", "and-invalid-edge", "and-write-order", "and-zero"]])
    assert rejected_edge["outcome"] == "rejected: ontology graph constraint"
    assert not [result for result in report(15, rejected_edge["revision"])["results"]
                if result["focus"] == "and-write-order"]

    rejected_partial = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": multi_revision, "from": 10, "to": 20},
        edits=[["create", "person", "and-zero", {}]])
    assert rejected_partial["outcome"] == "rejected: ontology graph constraint"
    corrected = write("ontologyGraphWrite",
        **{**graph, "dataRevision": multi_revision, "from": 10, "to": 20},
        edits=[["create", "person", "and-zero", {}], ["create", "organization", "and-zero", {}]])
    mid = report(15, corrected["revision"])
    assert mid["conforms"] and not [result for result in mid["results"]
                                    if result["focus"] == "and-order" and
                                    result["component"] == SH + "AndConstraintComponent"]
    end = report(20, corrected["revision"])
    end_issue, = [result for result in end["results"] if result["focus"] == "and-order" and
                  result["component"] == SH + "AndConstraintComponent"]
    assert not end["conforms"] and end_issue["matchedClasses"] == 0
    assert not [result for result in mid["results"] if result["focus"] == "and-write-order"]
    print("PASS: bounded SHACL relationship sh:and class conjunctions, subclass closure, zero/two matches, "
          "RDF round trip, snapshots, half-open atomic edge and class edits")



def logical_not_fixture(include_shapes=True, *, nested=False, datatype=False,
                         mixed=False, node_shape=False, duplicate=False, missing_class=False):
    documents = logical_or_fixture(include_shapes, datatype=datatype, include_or=False)
    if not include_shapes:
        return documents
    shapes = documents[1]["@graph"]
    property_shape = next(node for node in shapes if node.get("@id") == "_:or-customer")
    property_shape.pop(SH + "xone", None)
    if node_shape:
        shapes[0][SH + "not"] = [ref("_:not-excluded")]
    else:
        property_shape[SH + "not"] = [ref("_:not-excluded")]
    if duplicate:
        property_shape[SH + "not"].append(ref("_:not-extra"))
    if mixed:
        property_shape[SH + "or"] = [ref("_:or-list-1")]
    if not mixed:
        shapes[:] = [node for node in shapes
                     if node.get("@id") not in {"_:or-list-1", "_:or-list-2",
                                                  "_:or-person", "_:or-organization"}]
    operand = {"@id": "_:not-excluded", "@type": [SH + "NodeShape"]}
    if not missing_class:
        operand[SH + "class"] = [ref(BASE + "organization")]
    if nested:
        operand[SH + "property"] = [ref("_:not-nested")]
    shapes.append(operand)
    if duplicate:
        shapes.append({"@id": "_:not-extra", "@type": [SH + "NodeShape"],
                       SH + "class": [ref(BASE + "person")]})
    if nested:
        shapes.append({"@id": "_:not-nested", SH + "path": [ref(BASE + "person")]})
    return documents


def verify_logical_not(request, write, draft, publish):
    catalog = "not-classes"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    for name, document, diagnostic in [
        ("not-nested", logical_not_fixture(nested=True), "only one named sh:class"),
        ("not-datatype", logical_not_fixture(datatype=True), "relationship PropertyShape"),
        ("not-mixed", logical_not_fixture(mixed=True), "cannot be combined"),
        ("not-node-shape", logical_not_fixture(node_shape=True), "only on a relationship PropertyShape"),
        ("not-duplicate", logical_not_fixture(duplicate=True), "parameter must occur once"),
        ("not-missing-class", logical_not_fixture(missing_class=True), "exactly one named catalog class"),
    ]:
        preview = draft(name, "unused", document, catalog=catalog)
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    profile = logical_not_fixture()
    preview = draft("not-profile", "v1", profile, catalog=catalog)
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["predicate"] == "customer" and shape["notClass"] == "organization"
    publish("not-profile")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    roundtrip = draft("not-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["shapes"] == preview["shapes"] and roundtrip["definition"] == preview["definition"]

    schema = {"tenant": "A", "draft": "not-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    schema_revision = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    graph = {"tenant": "A", "catalog": catalog, "version": "v1", "schemaRevision": schema_revision,
             "from": 0, "to": 30, "source": "urn:not:test"}
    revision = schema_revision
    for class_id, key in [
        ("order", "not-order"), ("order", "not-write-order"),
        ("order", "not-org-order"), ("order", "not-hybrid-order"),
        ("order", "not-empty-order"), ("order", "not-zero-order"),
        ("order", "not-edge-order"), ("party", "not-person"),
        ("party", "not-org"), ("party", "not-hybrid"), ("party", "not-plain"),
    ]:
        receipt = write("ontologyGraphWrite", **{**graph, "dataRevision": revision},
                        edits=[["create", class_id, key, {}]])
        revision = receipt["revision"]
    for class_id, key in [("person", "not-person"), ("organization", "not-org"),
                          ("hybrid", "not-hybrid")]:
        receipt = write("ontologyGraphWrite", **{**graph, "dataRevision": revision},
                        edits=[["create", class_id, key, {}]])
        revision = receipt["revision"]
    graph["dataRevision"] = revision

    for assertion, subject, object, start, end in [
        ("not-person-legacy", "not-order", "not-person", 0, 30),
        ("not-org-legacy", "not-org-order", "not-org", 0, 30),
        ("not-hybrid-legacy", "not-hybrid-order", "not-hybrid", 0, 30),
        ("not-temporal-legacy", "not-write-order", "not-org", 10, 20),
    ]:
        receipt = write("ontologyAssert", **{**scope, "assertion": assertion,
            "predicate": "customer", "subject": subject, "object": object,
            "source": "urn:not:test", "from": start, "to": end})
        revision = receipt["revision"]

    for assertion, subject, object in [
        ("not-valid-person-write", "not-empty-order", "not-person"),
        ("not-valid-plain-write", "not-empty-order", "not-plain"),
    ]:
        receipt = write("ontologyGraphWrite", **{**graph, "dataRevision": revision},
                        edits=[["connect", "customer", assertion, subject, object]])
        revision = receipt["revision"]
    permitted_class = write("ontologyGraphWrite", **{**graph, "dataRevision": revision},
                            edits=[["create", "person", "not-plain", {}]])
    revision = permitted_class["revision"]

    def report(at, rev=revision):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": rev,
                        "at": at, "facts": "asserted"})

    initial = report(5)
    issues = [result for result in initial["results"]
              if result["component"] == SH + "NotConstraintComponent"]
    assert {issue["focus"] for issue in issues} == {"not-org-order", "not-hybrid-order"}, issues
    assert {issue["value"] for issue in issues} == {"not-org", "not-hybrid"}, issues
    assert not [result for result in initial["results"] if result["focus"] in {"not-empty-order", "not-zero-order"}]

    temporal = report(15)
    temporal_issue, = [result for result in temporal["results"]
                       if result["focus"] == "not-write-order" and
                       result["component"] == SH + "NotConstraintComponent"]
    assert temporal_issue["value"] == "not-org" and not temporal["conforms"]
    assert not [result for result in report(20)["results"]
                if result["focus"] == "not-write-order" and
                result["component"] == SH + "NotConstraintComponent"]

    rejected_edge = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": revision, "from": 10, "to": 20},
        edits=[["connect", "customer", "not-bad-edge", "not-edge-order", "not-org"]])
    assert rejected_edge["outcome"] == "rejected: ontology graph constraint"
    assert not [result for result in report(15, rejected_edge["revision"])["results"]
                if result["focus"] == "not-edge-order" and
                result["component"] == SH + "NotConstraintComponent"]

    rejected_class = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": revision, "from": 10, "to": 20},
        edits=[["create", "organization", "not-person", {}]])
    assert rejected_class["outcome"] == "rejected: ontology graph constraint"
    assert not [result for result in report(15, rejected_class["revision"])["results"]
                if result["focus"] == "not-order" and
                result["component"] == SH + "NotConstraintComponent"]
    print("PASS: bounded SHACL relationship sh:not class exclusion, subclass closure, RDF round trip, "
          "pinned snapshots, half-open atomic edge and class edits, and empty relationships")


def verify_logical_or(request, write, draft, publish):
    catalog = "or-classes"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    for name, document, diagnostic in [
        ("or-singleton", logical_or_fixture(singleton=True), "2 through 8"),
        ("or-nested", logical_or_fixture(nested=True), "only one named sh:class"),
        ("xone-singleton", logical_or_fixture(singleton=True, include_or=False), "2 through 8"),
        ("xone-nested", logical_or_fixture(nested=True, include_or=False), "only one named sh:class"),
        ("or-datatype", logical_or_fixture(datatype=True), "relationship PropertyShape"),
        ("xone-datatype", logical_or_fixture(datatype=True, include_or=False), "relationship PropertyShape"),
    ]:
        preview = draft(name, "unused", document, catalog=catalog)
        assert not preview["supported"] and diagnostic in preview["diagnostic"], (name, preview)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    xone_only = draft("xone-only-compile", "v-unused-xone", logical_or_fixture(include_or=False), catalog=catalog)
    assert xone_only["supported"] and xone_only["shapes"][0]["xoneClasses"] == ["person", "organization"]

    base_model = logical_or_fixture(include_shapes=False)
    base_preview = draft("or-base", "v0", base_model, catalog=catalog)
    assert base_preview["supported"] and base_preview["shapes"] == []
    publish("or-base")
    base_schema = {"tenant": "A", "draft": "or-schema-v0"}
    write("ontologySchemaDraft", **{**scope, **base_schema, "version": "v0"}, parts=0)
    base_plan = request({"op": "ontologySchemaPreview", **base_schema})
    base_schema_revision = write("ontologySchemaApply", **base_schema, base=base_plan["base"])["schemaRevision"]
    classes = base_plan["classes"]
    base_data_revision = base_schema_revision
    base_graph = {"tenant": "A", "catalog": catalog, "version": "v0", "schemaRevision": base_schema_revision,
                  "from": 0, "to": 30, "source": "urn:or:test"}
    for class_id, key in [
        *[("order", key) for key in ("bad-order", "person-order", "org-order", "write-order", "inferred-order", "hybrid-order")],
        *[("party", key) for key in ("party-bad", "party-person", "party-org", "party-hybrid")],
        ("person", "party-person"), ("organization", "party-org"), ("hybrid", "party-hybrid"),
    ]:
        created = write("ontologyGraphWrite", **{**base_graph, "dataRevision": base_data_revision},
                        edits=[["create", class_id, key, {}]])
        base_data_revision = created["revision"]

    profile = logical_or_fixture()
    preview = draft("or-profile", "v1", profile, catalog=catalog)
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["predicate"] == "customer" and shape["orClasses"] == ["person", "organization"]
    assert shape["xoneClasses"] == ["person", "organization"]
    publication = publish("or-profile")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    roundtrip = draft("or-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["shapes"] == preview["shapes"] and roundtrip["definition"] == preview["definition"]

    schema = {"tenant": "A", "draft": "or-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    schema_revision = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]

    def edge(assertion, subject, obj, start=0, stop=30, predicate="customer"):
        return write("ontologyAssert", **{**scope, "version": "v1", "assertion": assertion,
                    "predicate": predicate, "subject": subject, "object": obj, "source": "urn:or:test",
                    "from": start, "to": stop})["revision"]

    data_revision = schema_revision
    data_revision = edge("bad-legacy", "bad-order", "party-bad")
    data_revision = edge("person-legacy", "person-order", "party-person")
    data_revision = edge("inferred-only", "party-bad", "inferred-order", predicate="customer-of")
    data_revision = edge("hybrid-legacy", "hybrid-order", "party-hybrid")

    def report(revision, at, facts="asserted"):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": revision, "at": at, "facts": facts})

    invalid = report(data_revision, 5)
    issue, = [result for result in invalid["results"] if result["focus"] == "bad-order" and
               result["component"] == SH + "OrConstraintComponent"]
    assert not invalid["conforms"] and issue["component"] == SH + "OrConstraintComponent"
    assert issue["value"] == "party-bad"
    asserted = report(data_revision, 5, "asserted")
    assert not [issue for issue in asserted["results"] if issue["focus"] == "inferred-order"]
    entailed = report(data_revision, 5, "entailed")
    assert not entailed["conforms"] and any(issue["focus"] == "inferred-order" and
        issue["component"] == SH + "OrConstraintComponent" for issue in entailed["results"])
    assert report(data_revision, 5)["conforms"] is False
    assert not [r for r in report(data_revision, 5)["results"] if r["focus"] == "person-order"]
    assert not [r for r in report(data_revision, 5)["results"] if r["focus"] == "org-order"]
    hybrid_results = [r for r in report(data_revision, 5)["results"] if r["focus"] == "hybrid-order"]
    assert not [r for r in hybrid_results if r["component"] == SH + "OrConstraintComponent"]
    assert any(r["component"] == SH + "XoneConstraintComponent" for r in hybrid_results)

    graph = {"tenant": "A", "catalog": catalog, "version": "v1", "schemaRevision": schema_revision,
             "dataRevision": data_revision, "from": 0, "to": 30, "source": "urn:or:test"}
    valid_person = write("ontologyGraphWrite", **graph,
                         edits=[["connect", "customer", "person-write", "write-order", "party-person"]])["revision"]
    assert report(valid_person, 5)["conforms"] is False
    assert not [r for r in report(valid_person, 5)["results"] if r["focus"] == "write-order"]
    valid_org = write("ontologyGraphWrite", **{**graph, "dataRevision": valid_person},
                      edits=[["connect", "customer", "org-write", "org-order", "party-org"]])["revision"]
    assert report(valid_org, 5)["conforms"] is False
    assert not [r for r in report(valid_org, 5)["results"] if r["focus"] == "org-order"]

    rejected_xone = write("ontologyGraphWrite", 409, **{**graph, "dataRevision": valid_org, "from": 10, "to": 20},
                         edits=[["connect", "customer", "hybrid-write", "write-order", "party-hybrid"]])
    assert rejected_xone["outcome"] == "rejected: ontology graph constraint"
    assert not [r for r in report(rejected_xone["revision"], 15)["results"]
                if r["focus"] == "write-order" and r["value"] == "party-hybrid"]

    rejected_overlap = write("ontologyGraphWrite", 409,
                             **{**graph, "dataRevision": valid_org, "from": 10, "to": 20},
                             edits=[["create", "person", "party-org", {}]])
    assert rejected_overlap["outcome"] == "rejected: ontology graph constraint"
    assert not [r for r in report(rejected_overlap["revision"], 15)["results"]
                if r["focus"] == "org-order" and r["component"] == SH + "XoneConstraintComponent"]

    rejected = write("ontologyGraphWrite", 409, **{**graph, "dataRevision": valid_org, "from": 10, "to": 20},
                     edits=[["connect", "customer", "bad-write", "person-order", "party-bad"]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    after_reject = report(rejected["revision"], 15)
    assert not [r for r in after_reject["results"] if r["focus"] == "person-order"]
    # Classification changes are checked against already linked entities.
    classified = write("ontologyGraphWrite", **{**graph, "dataRevision": valid_org, "from": 10, "to": 20},
                       edits=[["create", "person", "party-bad", {}]])["revision"]
    assert not [r for r in report(classified, 15)["results"] if r["focus"] == "bad-order"]
    assert [r for r in report(classified, 20)["results"] if r["focus"] == "bad-order"]
    # Publish and exercise xone alone so neither zero-match rejection nor
    # failed atomic writes can be satisfied by the independent sh:or check.
    xone_scope = {"tenant": "A", "catalog": catalog, "version": "v2"}
    xone_preview = draft("xone-only-profile", "v2", logical_or_fixture(include_or=False), catalog=catalog)
    assert xone_preview["supported"] and xone_preview["shapes"][0]["xoneClasses"] == ["person", "organization"]
    publish("xone-only-profile")
    xone_schema = {"tenant": "A", "draft": "xone-schema-v2"}
    write("ontologySchemaDraft", **{**xone_scope, **xone_schema}, parts=0)
    xone_plan = request({"op": "ontologySchemaPreview", **xone_schema})
    xone_schema_revision = write("ontologySchemaApply", **xone_schema, base=xone_plan["base"])["schemaRevision"]
    xone_graph = {"tenant": "A", "catalog": catalog, "version": "v2", "schemaRevision": xone_schema_revision,
                  "from": 0, "to": 30, "source": "urn:xone-only:test"}
    xone_data_revision = xone_schema_revision
    for class_id, key in [
        ("order", "xone-zero-snapshot-order"), ("party", "xone-zero-snapshot-party"),
        ("order", "xone-zero-write-order"), ("party", "xone-zero-write-party"),
    ]:
        created = write("ontologyGraphWrite", **{**xone_graph, "dataRevision": xone_data_revision},
                        edits=[["create", class_id, key, {}]])
        xone_data_revision = created["revision"]
    xone_bad = write("ontologyAssert", **{**xone_scope, "assertion": "xone-zero-legacy",
        "predicate": "customer", "subject": "xone-zero-snapshot-order", "object": "xone-zero-snapshot-party",
        "source": "urn:xone-only:test", "from": 0, "to": 30})["revision"]

    def xone_report(revision, at):
        return request({"op": "ontologyValidateSnapshot", **xone_scope, "revision": revision, "at": at,
                        "facts": "asserted"})

    xone_zero = xone_report(xone_bad, 5)
    zero_issue, = [result for result in xone_zero["results"]
                   if result["focus"] == "xone-zero-snapshot-order"]
    assert not xone_zero["conforms"] and zero_issue["component"] == SH + "XoneConstraintComponent"
    assert zero_issue["value"] == "xone-zero-snapshot-party" and zero_issue["matchedAlternatives"] == 0
    xone_rejected = write("ontologyGraphWrite", 409,
        **{**xone_graph, "dataRevision": xone_bad, "from": 10, "to": 20},
        edits=[["connect", "customer", "xone-zero-write-edge",
                "xone-zero-write-order", "xone-zero-write-party"]])
    assert xone_rejected["outcome"] == "rejected: ontology graph constraint"
    assert not [result for result in xone_report(xone_rejected["revision"], 15)["results"]
                if result["focus"] == "xone-zero-write-order"]
    print("PASS: bounded SHACL relationship sh:or/sh:xone alternatives, xone-only zero-match snapshots and atomic rejection,"
          " RDF round trip, pinned temporal profiles and edge/classification writes")


def verify_logical_or_only(request, write, draft, publish):
    catalog = "or-only-classes"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}

    cross_graph = logical_or_only_fixture()
    foreign_cells = [node for node in cross_graph[1]["@graph"]
                     if node.get("@id") in ("_:or-list-1", "_:or-list-2")]
    cross_graph[1]["@graph"] = [node for node in cross_graph[1]["@graph"] if node not in foreign_cells]
    cross_graph.append({"@id": BASE + "foreign-shapes", "@graph": foreign_cells})
    duplicate = logical_or_only_fixture()
    duplicate_node = next(node for node in duplicate[1]["@graph"]
                          if node.get("@id") == "_:or-organization")
    duplicate_node[SH + "class"] = [ref(BASE + "person")]
    too_many = logical_or_only_fixture()
    too_many[0]["@graph"].extend(
        {"@id": BASE + f"or-extra-class-{index}", "@type": [OWL + "Class"]} for index in range(7)
    )
    too_many_graph = too_many[1]["@graph"]
    too_many_graph[:] = [node for node in too_many_graph
                         if not (isinstance(node.get("@id"), str) and node["@id"].startswith("_:or-list-")) and
                         node.get("@id") not in ("_:or-person", "_:or-organization")]
    too_many_shapes = [(BASE + "or-extra-shape-" + str(index), BASE + "or-extra-class-" + str(index))
                       for index in range(7)]
    list_cells = ["_:or-many-" + str(index) for index in range(9)]
    alternatives = [("_:or-person", BASE + "person"),
                    ("_:or-organization", BASE + "organization"),
                    *too_many_shapes]
    too_many_property = next(node for node in too_many_graph if node.get("@id") == "_:or-customer")
    too_many_property[SH + "or"] = [ref(list_cells[0])]
    for index, (shape_id, class_iri) in enumerate(alternatives):
        too_many_graph.append({"@id": shape_id, "@type": [SH + "NodeShape"], SH + "class": [ref(class_iri)]})
        too_many_graph.append({"@id": list_cells[index], RDF + "first": [ref(shape_id)],
                               RDF + "rest": [ref(list_cells[index + 1] if index < 8 else RDF + "nil")]})
    for name, document, diagnostic in [
        ("or-only-singleton", logical_or_only_fixture(singleton=True), "2 through 8"),
        ("or-only-nested", logical_or_only_fixture(nested=True), "only one named sh:class"),
        ("or-only-datatype", logical_or_only_fixture(datatype=True), "relationship PropertyShape"),
        ("or-only-duplicate", duplicate, "class alternatives must be distinct"),
        ("or-only-over-eight", too_many, "2 through 8 class alternatives"),
        ("or-only-cross-graph", cross_graph, "property shape graph"),
    ]:
        invalid = draft(name, "unused", document, catalog=catalog)
        assert not invalid["supported"] and diagnostic in invalid["diagnostic"], (name, invalid)
        rejected = write("ontologyValidate", 409, tenant="A", draft=name)
        assert rejected["outcome"] == "rejected: invalid ontology definition"

    base_model = logical_or_only_fixture(include_shapes=False)
    base_preview = draft("or-only-base", "v0", base_model, catalog=catalog)
    assert base_preview["supported"] and not base_preview["shapes"]
    publish("or-only-base")
    base_schema = {"tenant": "A", "draft": "or-only-schema-v0"}
    write("ontologySchemaDraft", **{**scope, **base_schema, "version": "v0"}, parts=0)
    base_plan = request({"op": "ontologySchemaPreview", **base_schema})
    base_schema_revision = write("ontologySchemaApply", **base_schema, base=base_plan["base"])["schemaRevision"]
    classes = base_plan["classes"]
    revision = base_schema_revision
    base_graph = {"tenant": "A", "catalog": catalog, "version": "v0", "schemaRevision": base_schema_revision,
                  "from": 0, "to": 30, "source": "urn:or-only:test"}
    entities = [
        *[("order", "or-only-" + name + "-order")
          for name in ("zero", "person", "organization", "hybrid", "edge-rollback", "temporal")],
        *[("party", "or-only-" + name + "-party")
          for name in ("zero", "person", "organization", "hybrid", "edge-rollback", "class-rollback", "temporal")],
        ("person", "or-only-person-party"),
        ("organization", "or-only-organization-party"),
        ("hybrid", "or-only-hybrid-party"),
    ]
    for class_id, key in entities:
        created = write("ontologyGraphWrite", **{**base_graph, "dataRevision": revision},
                        edits=[["create", class_id, key, {}]])
        revision = created["revision"]

    preview = draft("or-only-profile", "v1", logical_or_only_fixture(), catalog=catalog)
    assert preview["supported"], preview
    shape, = preview["shapes"]
    assert shape["predicate"] == "customer" and shape["orClasses"] == ["person", "organization"]
    assert "xoneClasses" not in shape
    publication = publish("or-only-profile")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1"})["document"]
    roundtrip = draft("or-only-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["shapes"] == preview["shapes"] and roundtrip["definition"] == preview["definition"]

    schema = {"tenant": "A", "draft": "or-only-schema-v1"}
    write("ontologySchemaDraft", **{**scope, **schema}, parts=0)
    plan = request({"op": "ontologySchemaPreview", **schema})
    schema_revision = write("ontologySchemaApply", **schema, base=plan["base"])["schemaRevision"]
    graph = {"tenant": "A", "catalog": catalog, "version": "v1", "schemaRevision": schema_revision,
             "dataRevision": revision, "from": 0, "to": 30, "source": "urn:or-only:test"}

    def edge(assertion, subject, obj, start=0, stop=30):
        nonlocal revision
        receipt = write("ontologyAssert", **{**scope, "assertion": assertion, "predicate": "customer",
                       "subject": subject, "object": obj, "source": "urn:or-only:test",
                       "from": start, "to": stop})
        revision = receipt["revision"]
        return revision

    edge("or-only-zero-edge", "or-only-zero-order", "or-only-zero-party")
    edge("or-only-person-edge", "or-only-person-order", "or-only-person-party")
    edge("or-only-organization-edge", "or-only-organization-order", "or-only-organization-party")
    edge("or-only-overlap-edge", "or-only-hybrid-order", "or-only-hybrid-party")
    edge("or-only-temporal-edge", "or-only-temporal-order", "or-only-temporal-party")

    def report(at, pinned=revision):
        return request({"op": "ontologyValidateSnapshot", **scope, "revision": pinned, "at": at, "facts": "asserted"})

    initial = report(5)
    issue, = [result for result in initial["results"] if result["focus"] == "or-only-zero-order"]
    assert not initial["conforms"] and issue["component"] == SH + "OrConstraintComponent"
    assert issue["value"] == "or-only-zero-party"
    assert not [result for result in initial["results"]
                if result["focus"] in ("or-only-person-order", "or-only-organization-order", "or-only-hybrid-order")]

    temporal_change = write("ontologyGraphWrite", **{**graph, "dataRevision": revision, "from": 10, "to": 20},
                            edits=[["create", "hybrid", "or-only-temporal-party", {}]])["revision"]
    before, during, after = report(5, temporal_change), report(15, temporal_change), report(20, temporal_change)
    assert [r for r in before["results"] if r["focus"] == "or-only-temporal-order"]
    assert not [r for r in during["results"] if r["focus"] == "or-only-temporal-order"]
    assert [r for r in after["results"] if r["focus"] == "or-only-temporal-order"]

    edge_rollback = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": temporal_change, "from": 10, "to": 20},
        edits=[["connect", "customer", "or-only-invalid-edge",
                "or-only-edge-rollback-order", "or-only-zero-party"]])
    assert edge_rollback["outcome"] == "rejected: ontology graph constraint"
    assert not [r for r in report(15, edge_rollback["revision"])["results"]
                if r["focus"] == "or-only-edge-rollback-order"]

    class_rollback = write("ontologyGraphWrite", 409,
        **{**graph, "dataRevision": temporal_change},
        edits=[["create", "order", "or-only-class-rollback-order", {}],
               ["connect", "customer", "or-only-invalid-class-edge",
                "or-only-class-rollback-order", "or-only-class-rollback-party"]])
    assert class_rollback["outcome"] == "rejected: ontology graph constraint"
    assert request({"op": "query", "at": 15, "plan": {
        "op": "scan", "table": classes["order"]["relation"], "key": "or-only-class-rollback-order"
    }})["rows"] == []
    print("PASS: SHACL relationship sh:or independently accepts one or overlapping subclass matches, "
          "rejects zero matches, pins half-open class history, rolls back edge/class batches, and round-trips RDF")


def closed_fixture():
    return [
        {"@id": MODEL, "@graph": [
            {"@id": BASE + "parent-order", "@type": [OWL + "Class"]},
            {"@id": BASE + "order", "@type": [OWL + "Class"]},
            {"@id": BASE + "order", RDFS + "subClassOf": [ref(BASE + "parent-order")]},
            {"@id": BASE + "independent-owner", "@type": [OWL + "Class"]},
            {"@id": BASE + "mixed-order", "@type": [OWL + "Class"],
             RDFS + "subClassOf": [ref(BASE + "order"), ref(BASE + "independent-owner")]},
            {"@id": BASE + "supplier", "@type": [OWL + "Class"]},
            {"@id": BASE + "approved-note", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "active", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "order")], RDFS + "range": [ref(XSD + "boolean")]},
            {"@id": BASE + "private-note", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "parent-order")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "independent-note", "@type": [OWL + "DatatypeProperty"],
             RDFS + "domain": [ref(BASE + "independent-owner")], RDFS + "range": [ref(XSD + "string")]},
            {"@id": BASE + "has-approved-supplier", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "parent-order")], RDFS + "range": [ref(BASE + "supplier")]},
            {"@id": BASE + "has-private-supplier", "@type": [OWL + "ObjectProperty"],
             RDFS + "domain": [ref(BASE + "parent-order")], RDFS + "range": [ref(BASE + "supplier")]},
        ]},
        {"@id": SHAPES, "@graph": [
            {"@id": BASE + "parent-order-open-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "parent-order")],
             SH + "property": [ref("_:private-supplier-shape")]},
            {"@id": "_:private-supplier-shape", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "has-private-supplier")],
             SH + "nodeKind": [ref(SH + "IRI")],
             SH + "class": [ref(BASE + "supplier")]},
            {"@id": BASE + "closed-order-shape", "@type": [SH + "NodeShape"],
             SH + "targetClass": [ref(BASE + "order")], SH + "closed": [literal("true", XSD + "boolean")],
             SH + "property": [ref("_:approved-note-shape"), ref("_:active-shape"),
                              ref("_:approved-supplier-shape")]},
            {"@id": "_:approved-note-shape", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "approved-note")], SH + "nodeKind": [ref(SH + "Literal")]},
            {"@id": "_:active-shape", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "active")], SH + "nodeKind": [ref(SH + "Literal")]},
            {"@id": "_:approved-supplier-shape", "@type": [SH + "PropertyShape"],
             SH + "path": [ref(BASE + "has-approved-supplier")], SH + "nodeKind": [ref(SH + "IRI")]},
        ]},
    ]


def verify_closed_shapes(request, write, draft, publish):
    catalog = "closed-profile"
    scope = {"tenant": "A", "catalog": catalog, "version": "v1"}
    model = closed_fixture()
    preview = draft("closed-model", "v1", model, catalog=catalog)
    assert preview["supported"] is True, preview
    closed_shape, = [shape for shape in preview["shapes"] if "closedProperties" in shape]
    assert closed_shape["closedProperties"] == ["active", "approved-note", "has-approved-supplier"]
    property_shapes = {shape.get("property", shape.get("predicate")): shape for shape in preview["shapes"]
                       if not shape.get("closedOnly")}
    assert property_shapes["approved-note"]["nodeKind"] == SH + "Literal"
    assert property_shapes["has-approved-supplier"]["nodeKind"] == SH + "IRI"
    assert property_shapes["active"]["nodeKind"] == SH + "Literal"

    wrong_datatype_kind = closed_fixture()
    next(node for node in wrong_datatype_kind[1]["@graph"]
         if node.get("@id") == "_:approved-note-shape")[SH + "nodeKind"] = [ref(SH + "IRI")]
    unsupported = draft("closed-node-kind-datatype-mismatch", "node-kind-datatype-mismatch",
                        wrong_datatype_kind, catalog=catalog)
    assert unsupported["supported"] is False and "sh:Literal for datatype properties" in unsupported["diagnostic"]

    wrong_relationship_kind = closed_fixture()
    next(node for node in wrong_relationship_kind[1]["@graph"]
         if node.get("@id") == "_:approved-supplier-shape")[SH + "nodeKind"] = [ref(SH + "Literal")]
    unsupported = draft("closed-node-kind-relationship-mismatch", "node-kind-relationship-mismatch",
                        wrong_relationship_kind, catalog=catalog)
    assert unsupported["supported"] is False and "sh:IRI for relationship properties" in unsupported["diagnostic"]

    unsupported_node_kind = closed_fixture()
    next(node for node in unsupported_node_kind[1]["@graph"]
         if node.get("@id") == "_:approved-note-shape")[SH + "nodeKind"] = [ref(SH + "BlankNodeOrIRI")]
    unsupported = draft("closed-node-kind-unsupported", "node-kind-unsupported",
                        unsupported_node_kind, catalog=catalog)
    assert unsupported["supported"] is False and "sh:IRI for relationship properties" in unsupported["diagnostic"]

    node_shape_kind = closed_fixture()
    next(node for node in node_shape_kind[1]["@graph"]
         if node.get("@id") == BASE + "closed-order-shape")[SH + "nodeKind"] = [ref(SH + "IRI")]
    unsupported = draft("closed-node-kind-node-shape", "node-kind-node-shape",
                        node_shape_kind, catalog=catalog)
    assert unsupported["supported"] is False and "only on a PropertyShape" in unsupported["diagnostic"]

    unsupported_boolean_bound = closed_fixture()
    next(node for node in unsupported_boolean_bound[1]["@graph"]
         if node.get("@id") == "_:active-shape")[SH + "minInclusive"] = [literal("0.0", XSD + "decimal")]
    unsupported = draft("closed-node-kind-boolean-bound", "node-kind-boolean-bound",
                        unsupported_boolean_bound, catalog=catalog)
    assert unsupported["supported"] is False and "inclusive numeric bounds support only adopted" in unsupported["diagnostic"]

    inherited_datatype_shape = closed_fixture()
    inherited_datatype_shape[1]["@graph"].extend([
        {"@id": BASE + "closed-inherited-note-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "order")], SH + "closed": [literal("true", XSD + "boolean")],
         SH + "property": [ref("_:inherited-note-shape")]},
        {"@id": "_:inherited-note-shape", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + "private-note")], SH + "nodeKind": [ref(SH + "Literal")]},
    ])
    inherited_preview = draft("closed-inherited-datatype-node-kind", "inherited-datatype-node-kind",
                              inherited_datatype_shape, catalog=catalog)
    assert inherited_preview["supported"] is True, inherited_preview
    assert any(shape.get("property") == "private-note" and shape.get("nodeKind") == SH + "Literal"
               for shape in inherited_preview["shapes"])

    unrelated_inherited_shape = closed_fixture()
    unrelated_inherited_shape[1]["@graph"].extend([
        {"@id": BASE + "closed-inherited-note-shape", "@type": [SH + "NodeShape"],
         SH + "targetClass": [ref(BASE + "independent-owner")],
         SH + "property": [ref("_:inherited-note-shape")]},
        {"@id": "_:inherited-note-shape", "@type": [SH + "PropertyShape"],
         SH + "path": [ref(BASE + "private-note")], SH + "nodeKind": [ref(SH + "Literal")]},
    ])
    unrelated_preview = draft("closed-unrelated-inherited-datatype", "unrelated-inherited-datatype",
                              unrelated_inherited_shape, catalog=catalog)
    assert unrelated_preview["supported"] is False and "matching sh:targetClass" in unrelated_preview["diagnostic"]

    disabled_closed = closed_fixture()
    disabled_shape = next(node for node in disabled_closed[1]["@graph"]
                          if node.get("@id") == BASE + "closed-order-shape")
    disabled_shape[SH + "closed"] = [literal("false", XSD + "boolean")]
    disabled_shape[SH + "ignoredProperties"] = [ref("_:ignored-property-list")]
    disabled_shape[SH + "property"] = [ref("_:approved-note-shape")]
    disabled_shapes = disabled_closed[1]["@graph"]
    disabled_shapes[:] = [node for node in disabled_shapes
                          if node.get("@id") not in ("_:active-shape", "_:approved-supplier-shape")]
    disabled_note_shape = next(node for node in disabled_shapes
                               if node.get("@id") == "_:approved-note-shape")
    disabled_note_shape[SH + "datatype"] = [ref(XSD + "string")]
    disabled_preview = draft("closed-disabled", "disabled", disabled_closed, catalog=catalog)
    assert disabled_preview["supported"] is True, disabled_preview
    assert not any("closedProperties" in shape for shape in disabled_preview["shapes"])

    ignored = closed_fixture()
    next(node for node in ignored[1]["@graph"] if node.get("@id") == BASE + "closed-order-shape")[SH + "ignoredProperties"] = [ref("_:ignored-property-list")]
    unsupported = draft("closed-ignored-properties", "ignored", ignored, catalog=catalog)
    assert unsupported["supported"] is False and "ignoredProperties" in unsupported["diagnostic"]

    alternate = closed_fixture()
    next(node for node in alternate[1]["@graph"] if node.get("@id") == BASE + "closed-order-shape").pop(SH + "targetClass")
    next(node for node in alternate[1]["@graph"] if node.get("@id") == BASE + "closed-order-shape")[SH + "targetSubjectsOf"] = [ref(BASE + "has-private-supplier")]
    unsupported = draft("closed-alternate-target", "alternate", alternate, catalog=catalog)
    assert unsupported["supported"] is False and "targetClass" in unsupported["diagnostic"]

    cross_graph = closed_fixture()
    next(node for node in cross_graph[1]["@graph"] if node.get("@id") == BASE + "closed-order-shape").pop(SH + "closed")
    cross_graph[0]["@graph"].append({"@id": BASE + "closed-order-shape",
                                     SH + "closed": [literal("true", XSD + "boolean")]})
    unsupported = draft("closed-cross-graph", "cross-graph", cross_graph, catalog=catalog)
    assert unsupported["supported"] is False and "targetClass declarations must share one graph" in unsupported["diagnostic"]

    duplicate_target = closed_fixture()
    duplicate_target[0]["@graph"].append({"@id": BASE + "closed-order-shape",
        SH + "targetClass": [ref(BASE + "order")]})
    unsupported = draft("closed-duplicate-target-graph", "duplicate-target", duplicate_target, catalog=catalog)
    assert unsupported["supported"] is False and "targetClass declarations must share one graph" in unsupported["diagnostic"]

    duplicate_path = closed_fixture()
    duplicate_path[0]["@graph"].append({"@id": "_:active-shape", SH + "path": [ref(BASE + "active")]})
    unsupported = draft("closed-duplicate-path-graph", "duplicate-path", duplicate_path, catalog=catalog)
    assert unsupported["supported"] is False and "path declarations must share one graph" in unsupported["diagnostic"]

    annotated_path = closed_fixture()
    next(node for node in annotated_path[1]["@graph"] if node.get("@id") == "_:approved-note-shape")[RDFS + "label"] = [literal("Active flag", XSD + "string")]
    assert draft("closed-annotated-path", "annotated-path", annotated_path, catalog=catalog)["supported"] is True

    node_type_cross_graph = closed_fixture()
    next(node for node in node_type_cross_graph[1]["@graph"] if node.get("@id") == BASE + "closed-order-shape").pop("@type")
    node_type_cross_graph[0]["@graph"].append({"@id": BASE + "closed-order-shape", "@type": [SH + "NodeShape"]})
    unsupported = draft("closed-node-type-cross-graph", "node-type-cross-graph", node_type_cross_graph,
                        catalog=catalog)
    assert unsupported["supported"] is False and "NodeShape declaration" in unsupported["diagnostic"]

    property_type_cross_graph = closed_fixture()
    next(node for node in property_type_cross_graph[1]["@graph"] if node.get("@id") == "_:approved-note-shape").pop("@type")
    property_type_cross_graph[0]["@graph"].append({"@id": "_:approved-note-shape", "@type": [SH + "PropertyShape"]})
    unsupported = draft("closed-property-type-cross-graph", "property-type-cross-graph", property_type_cross_graph,
                        catalog=catalog)
    assert unsupported["supported"] is False and "PropertyShape declaration" in unsupported["diagnostic"]

    complex_path = closed_fixture()
    next(node for node in complex_path[1]["@graph"] if node.get("@id") == "_:approved-note-shape")[SH + "path"] = [ref("_:complex-path")]
    unsupported = draft("closed-complex-path", "complex-path", complex_path, catalog=catalog)
    assert unsupported["supported"] is False and "named property IRI" in unsupported["diagnostic"]

    publication = publish("closed-model")
    exported = request({"op": "ontologyExport", **scope, "format": "nquads-v1", "revision": publication})["document"]
    assert f"<{SH}closed> \"true\"^^<{XSD}boolean>" in exported
    roundtrip = draft("closed-roundtrip", "v2", exported, "nquads-v1", catalog=catalog)
    assert roundtrip["supported"] is True
    assert [shape["closedProperties"] for shape in roundtrip["shapes"] if "closedProperties" in shape] == [
        ["active", "approved-note", "has-approved-supplier"]
    ]
    roundtrip_properties = {shape.get("property", shape.get("predicate")): shape for shape in roundtrip["shapes"]
                            if not shape.get("closedOnly")}
    assert roundtrip_properties["approved-note"]["nodeKind"] == SH + "Literal"
    assert roundtrip_properties["has-approved-supplier"]["nodeKind"] == SH + "IRI"
    assert roundtrip_properties["active"]["nodeKind"] == SH + "Literal"

    schema_draft = "closed-schema"
    write("ontologySchemaDraft", tenant="A", catalog=catalog, version="v1", draft=schema_draft, parts=0)
    plan = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": schema_draft})
    schema_revision = write("ontologySchemaApply", tenant="A", draft=schema_draft, base=plan["base"])["schemaRevision"]
    classes = plan["classes"]
    order_table = classes["order"]["relation"]
    parent_table = classes["parent-order"]["relation"]
    allowed_field = next(prop["field"] for prop in classes["order"]["properties"] if prop["id"] == "approved-note")
    parent_private_field = next(prop["field"] for prop in classes["parent-order"]["properties"] if prop["id"] == "private-note")
    # Keep each secured write within the replicated command's 512-byte envelope.
    baseline = write("secWrite", changes=[
        {"op": "set", "table": parent_table, "key": "closed-good", "from": 0, "to": 30,
         "value": {"tenant": "A"}},
        {"op": "set", "table": parent_table, "key": "closed-parent-only", "from": 0, "to": 30,
         "value": {"tenant": "A"}},
    ])["revision"]
    baseline = write("secWrite", changes=[
        {"op": "set", "table": parent_table, "key": "closed-legacy", "from": 10, "to": 20,
         "value": {"tenant": "A", parent_private_field: "legacy"}},
    ])["revision"]
    baseline = write("secWrite", changes=[
        {"op": "set", "table": order_table, "key": "closed-good", "from": 0, "to": 30,
         "value": {"tenant": "A", allowed_field: "approved"}},
        {"op": "set", "table": order_table, "key": "closed-legacy", "from": 10, "to": 20,
         "value": {"tenant": "A", allowed_field: "ok"}},
    ])["revision"]
    baseline = write("secWrite", changes=[
        {"op": "set", "table": classes["supplier"]["relation"], "key": "closed-supplier", "from": 0,
         "value": {"tenant": "A"}},
    ])["revision"]
    baseline = write("ontologyAssert", **scope, predicate="has-approved-supplier", subject="closed-good",
                     assertion="closed-approved-edge", object="closed-supplier", source="urn:closed:allowed",
                     **{"from": 0, "to": 30})["revision"]

    write("secPolicy", key="closed-assertion-export", value={
        "effect": "allow", "action": "export", "role": "security-admin", "table": "*", "columns": "*",
    })
    assertion_export = request({"op": "ontologyAssertions", **scope, "predicate": "has-approved-supplier",
        "entity": "closed-good", "direction": "outgoing", "at": 15, "revision": baseline,
        "format": "nquads-v1"})["document"]

    assert assertion_export.count("AssertionSlice") == 1, assertion_export

    def import_closed_assertions(document, draft_name, base, status=200):
        raw = document.encode("utf-8")
        chunks = [raw[offset:offset+96].hex() for offset in range(0, len(raw), 96)]
        key = {"tenant": "A", "draft": draft_name}
        write("ontologyAssertionImportDraft", **{**scope, **key}, format="nquads-v1",
              base=base, parts=len(chunks))
        for index, chunk in enumerate(chunks):
            write("ontologyAssertionImportPart", **{**scope, **key}, index=index, hex=chunk)
        return write("ontologyAssertionImportApply", status, **{**scope, **key})

    allowed_import = import_closed_assertions(assertion_export, "closed-import-allowed", baseline)
    assert allowed_import["outcome"] == "applied", allowed_import
    # Assertion-export rows encode predicate and entity values as typed string literals,
    # not RDF resource IRIs. Rewrite the literal fields so the denial case remains a
    # valid export profile and reaches the closed-shape gate.
    unauthorized_import_document = assertion_export.replace(
        '"has-approved-supplier"', '"has-private-supplier"').replace(
        '"closed-approved-edge"', '"closed-private-edge"')
    rejected_import = import_closed_assertions(
        unauthorized_import_document, "closed-import-unauthorized", allowed_import["revision"], 409)
    assert rejected_import["outcome"] == "rejected: ontology graph constraint"
    denied_rows = request({"op": "ontologyAssertions", **scope, "predicate": "has-private-supplier",
        "entity": "closed-good", "direction": "outgoing", "at": 15,
        "revision": rejected_import["revision"]})["rows"]
    assert not denied_rows
    allowed_import_on_invalid_focus = import_closed_assertions(
        assertion_export.replace('"closed-good"', '"closed-legacy"').replace(
            '"closed-approved-edge"', '"closed-invalid-focus-edge"'),
        "closed-import-allowed-on-invalid-focus", allowed_import["revision"], 409)
    assert allowed_import_on_invalid_focus["outcome"] == "rejected: ontology graph constraint"
    invalid_focus_edges = request({"op": "ontologyAssertions", **scope, "predicate": "has-approved-supplier",
        "entity": "closed-legacy", "direction": "outgoing", "at": 15,
        "revision": allowed_import_on_invalid_focus["revision"]})["rows"]
    assert not invalid_focus_edges, invalid_focus_edges
    baseline = allowed_import["revision"]

    def report(at, revision=baseline):
        return request({"op": "ontologyValidateSnapshot", **scope, "at": at,
                       "revision": revision, "facts": "asserted"})

    assert report(15, rejected_import["revision"])["results"] == report(15, allowed_import["revision"])["results"]
    assert report(15, allowed_import_on_invalid_focus["revision"])["results"] == report(15, baseline)["results"]
    assert report(9)["conforms"] is True
    during = report(15)
    assert during["conforms"] is False and len(during["results"]) == 1
    issue, = during["results"]
    assert issue["component"] == SH + "ClosedConstraintComponent"
    assert issue["focus"] == "closed-legacy" and issue["property"] == "private-note"
    assert issue["value"] == "legacy"
    assert report(20)["conforms"] is True

    parent_only_edge = write("ontologyGraphWrite", tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=baseline, **{"from": 20}, to=25,
        source="urn:closed:parent-only",
        edits=[["connect", "has-private-supplier", "closed-parent-only-edge", "closed-parent-only", "closed-supplier"]])
    assert parent_only_edge["revision"] > baseline and report(22, parent_only_edge["revision"])["conforms"] is True

    wrong_kind_write = write("ontologyGraphWrite", 409, tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=baseline, **{"from": 20}, to=25,
        source="urn:closed:wrong-node-kind",
        edits=[["connect", "has-approved-supplier", "closed-wrong-kind-edge", "closed-good", "not-an-entity"]])
    assert wrong_kind_write["outcome"] == "rejected: temporal referential integrity"
    wrong_kind_rows = request({"op": "ontologyAssertions", **scope, "predicate": "has-approved-supplier",
        "entity": "closed-good", "direction": "outgoing", "at": 22,
        "revision": wrong_kind_write["revision"]})["rows"]
    assert not any(row["values"]["assertion"] == "closed-wrong-kind-edge" for row in wrong_kind_rows)

    private_edge = write("ontologyAssert", **scope, predicate="has-private-supplier", subject="closed-legacy",
                         assertion="closed-private-edge", object="closed-supplier", source="urn:closed:legacy",
                         **{"from": 12, "to": 16})["revision"]
    edge_report = report(15, private_edge)
    assert len(edge_report["results"]) == 2
    assert any(issue["property"] == "has-private-supplier" and issue["value"] == "closed-supplier"
               for issue in edge_report["results"])
    assert report(17, private_edge)["results"][0]["property"] == "private-note"

    rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=parent_only_edge["revision"], **{"from": 10}, source="urn:closed:test",
        to=20, edits=[["correct", "order", "closed-legacy", {"approved-note": "would partially update"}]])
    assert rejected["outcome"] == "rejected: ontology graph constraint"
    owner_rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=baseline, **{"from": 10}, to=20, source="urn:closed:owner-edit",
        edits=[["correct", "parent-order", "closed-good", {"private-note": "must roll back"}]])
    assert owner_rejected["outcome"] == "rejected: ontology graph constraint"
    owner_unchanged = request({"op": "query", "at": 15, "revision": owner_rejected["revision"],
        "plan": {"op": "scan", "table": parent_table, "key": "closed-good"}})["rows"]
    assert parent_private_field not in owner_unchanged[0]["values"]
    unchanged = request({"op": "query", "at": 15, "revision": rejected["revision"],
                         "plan": {"op": "scan", "table": order_table, "key": "closed-legacy"}})["rows"]
    assert unchanged[0]["values"][allowed_field] == "ok"
    parent_unchanged = request({"op": "query", "at": 15, "revision": rejected["revision"],
                                "plan": {"op": "scan", "table": parent_table, "key": "closed-legacy"}})["rows"]
    assert parent_unchanged[0]["values"][parent_private_field] == "legacy"
    edge_rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=private_edge, **{"from": 20}, to=25,
        source="urn:closed:test-edge", edits=[["connect", "has-private-supplier", "closed-private-graph-edge",
                                                "closed-good", "closed-supplier"]])
    assert edge_rejected["outcome"] == "rejected: ontology graph constraint"
    assert report(22, edge_rejected["revision"])["conforms"] is True
    accepted = write("ontologyGraphWrite", tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=private_edge, **{"from": 20}, to=25,
        source="urn:closed:test", edits=[["correct", "order", "closed-good", {"approved-note": "updated"}]])
    assert accepted["revision"] > private_edge
    assert report(20, accepted["revision"])["conforms"] is True

    mixed_revision = write("ontologyGraphWrite", tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=accepted["revision"], **{"from": 30}, to=40,
        source="urn:closed:multiple-inheritance",
        edits=[["create", "mixed-order", "closed-mi", {}],
               ["create", "independent-owner", "closed-mi", {}]])["revision"]
    owner_class = classes["independent-owner"]
    owner_table = owner_class["relation"]
    owner_field = next(prop["field"] for prop in owner_class["properties"] if prop["id"] == "independent-note")
    mixed_rejected = write("ontologyGraphWrite", 409, tenant="A", catalog=catalog, version="v1",
        schemaRevision=schema_revision, dataRevision=mixed_revision, **{"from": 32}, to=35,
        source="urn:closed:multiple-inheritance",
        edits=[["correct", "independent-owner", "closed-mi", {"independent-note": "omitted by closed target"}]])
    assert mixed_rejected["outcome"] == "rejected: ontology graph constraint"
    owner_rows = request({"op": "query", "at": 33, "revision": mixed_rejected["revision"],
                          "plan": {"op": "scan", "table": owner_table, "key": "closed-mi"}})["rows"]
    assert owner_rows and owner_field not in owner_rows[0]["values"]

    mixed_seed = write("secWrite", changes=[{"op": "set", "table": owner_table, "key": "closed-mi",
        "from": 30, "to": 40, "value": {"tenant": "A", owner_field: "legacy"}}])
    mixed_snapshot = report(33, mixed_seed["revision"])
    assert any(issue["focus"] == "closed-mi" and issue["property"] == "independent-note" and
               issue["value"] == "legacy" for issue in mixed_snapshot["results"]), mixed_snapshot

    print("PASS: bounded SHACL sh:closed targetClass profile rejects undeclared adopted properties, "
          "reports pinned half-open snapshots, rolls back staged writes, and preserves RDF round trips")


