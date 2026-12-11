# Versioned ontology catalog

The authenticated `POST /v1/execute` endpoint accepts catalog commands on native Raft and the WASI guest. Supply your tenant with each operation. RaftDB checks that it matches your current replicated identity. The authenticated principal supplies the author, validator, reviewer and publisher. Each write requires an idempotency key `ik`. A successful write response means the command committed and applied.

Tenant security administrators can perform catalog operations for their own tenant. Grant `ontology-author` to create, upload and validate drafts, `ontology-reviewer` to approve them, and `ontology-publisher` to publish them. These roles can read drafts and publications within their tenant. `ontology-reader` grants access to publications. Reads use a current quorum fence and the current identity even when requesting an older revision.

Enable catalog writes after all replicas have upgraded to a build that supports the new replicated commands.

## Publishing

1. Call `ontologyDraft` with `tenant`, `draft`, `catalog`, `version`, `source` and `parts`. The source is an opaque reference to the original publication artifact. Each draft ID identifies one candidate for an immutable version.
2. Encode the JSON document as UTF-8 bytes and divide it into 1–512 chunks of at most 96 bytes. Send each chunk with `ontologyPart` and the fields `tenant`, `draft`, zero-based `index`, and lowercase `hex`. Chunks can arrive out of order. An identical chunk can be sent again. Use a fresh draft ID when changing a chunk's content.
3. Call `ontologyValidate` with `tenant` and `draft`. It validates the complete definition, reference targets and stable term IDs. After validation, `ontologyDraftStatus` returns the complete document for review. Before validation, it returns metadata and the number of parts received.
4. Approve with `ontologyReview` and publish with `ontologyPublish`, each with `tenant` and `draft`. Publication adds the whole definition and term identity records in one replicated transaction. A matching repeat returns the original `publicationRevision`. A different definition or source for the same catalog version returns a conflict.
5. Call `ontologyGet` with `tenant`, `catalog`, and `version`. Optionally supply the recorded Raft `revision` to see whether that version had already been published. A tenant can keep querying an older version after publishing a new one.

The command envelope must fit the existing 511-byte Raft limit after the gateway adds the authenticated actor and timestamp. Use a new idempotency key to retry a request that was rejected and that you have since corrected.

## Definition

```json
{
  "classes": [
    {"id": "order", "name": "Purchase order"},
    {"id": "supplier", "name": "Supplier"}
  ],
  "properties": [
    {"id": "delivery-date", "name": "Delivery date", "class": "order", "type": "date"}
  ],
  "relationships": [
    {"id": "supplied-by", "name": "Supplied by", "source": "order", "target": "supplier"}
  ],
  "rules": []
}
```

Term IDs are unique across the four lists within a tenant's catalog. The catalog preserves an ID's kind and binding across publications, including the owner and type of a property, the endpoints of a relationship, or the children and parents of a rule. Labels can change under the same ID. A rule has `id`, `kind`, `child` and `parent`. The supported declarations are `subclass` between classes and `subproperty` between relationships. Property declarations support `string`, `integer`, `boolean`, `number`, `bigint`, `decimal`, `bytes`, `date`, `time`, `instant` and `zone`.
## Ontology schema adoption

An ontology publisher or a security administrator can compile a published version into ordinary named temporal relations in their own tenant. Every class receives a relation and the logical key `(tenant, entityKey)`. Each property gets a field, its declared scalar type, and its optional `required` and `unique` constraints. Uniqueness compares canonical scalar values over overlapping effective intervals within the tenant. A relation with named class and property IDs keeps the same generated names in later catalog versions.

Use the existing `/v1/execute` endpoint for all operations. Each write carries its own `ik`.

1. `ontologySchemaDraft` takes `tenant`, `draft`, `catalog`, `version` and `parts`. Pass `parts: 0` to derive all names for a new schema. For legacy adoption, encode a JSON map keyed by class ID. Each mapped class includes `relation` and `fields`, with each property ID mapped to its existing field. Upload the map in the same hex chunks as the catalog using `ontologySchemaPart` with `tenant`, `draft`, `index` and `hex`.
2. `ontologySchemaPreview` takes `tenant` and `draft` plus optional `revision`. It returns `publicationRevision`, the resolved `classes`, declared `relationships`, and the preview's `base` revision. Legacy adoption validates the tenant's existing rows, including their currently recorded effective history, against its mapped types and constraints.
3. `ontologySchemaApply` takes `tenant`, `draft` and the preview's `base`. It rechecks current data and concurrent schema changes inside a committed transaction. An exact reapplication returns the original `schemaRevision`. A conflicting mapping, a stale active schema, or invalid existing data rejects the entire adoption.
4. `ontologySchemaGet` takes `tenant`, `catalog`, `version` and optional `revision`. It returns the adopted schema, actor and `schemaRevision`, subject to current catalog access.

For example, `{"supplier":{"relation":"legacySupplier","fields":{"legal-name":"companyName"}}}` maps an existing supplier relation and preserves its entity keys, fields, and earlier temporal revisions. Later versions must retain adopted relation and field bindings. A row is written through normal `secWrite` using the relation and field names returned by preview, with the caller's existing write authorization. Read and history policy continues to apply to ordinary scans. `TYPED-VALUES.md` defines the envelopes accepted for exact decimal, big integer, byte, date, time, instant and zone values.

## Named relationship assertions

A relationship declaration can include `maxTargets`, an integer from 1 to 64. RaftDB counts distinct targets of that predicate for one subject at each effective instant, within the tenant and catalog. Independent assertions can cite different sources for the same target. The cardinality bound is part of the stable relationship binding across catalog versions. Omitting `maxTargets` leaves the target count unrestricted.

Draft validation reports `rejected: minimum relationship cardinality unsupported` for `minTargets`. Enforcing a lower bound requires a commit that writes the entity and its required edges atomically. An exactly-one relationship needs both bounds.

Write an assertion through `ontologyAssert` on `/v1/execute`. Supply `tenant`, `catalog`, adopted `version`, `assertion`, `predicate`, `subject`, `object`, `source` and `ik`. The subject and object use the original entity keys on the declared source and target classes. An optional `from` sets the inclusive effective start in UTC milliseconds. It defaults to recorded time. With an explicit start, `to` can set an exclusive end. The gateway records the authenticated writer and Raft supplies the recording revision. The source is an application-provided reference. The same envelope limit applies to assertions.

Use the original assertion ID, version, subject and predicate for a correction. The corrected interval can point to a different object. Earlier transaction revisions still show their original writers, sources and targets. Use `ontologyRetract` with the same fields and matching object to record a retraction for an effective interval. Endpoint rows must cover an asserted interval in its entirety. A write that would leave a live assertion without either endpoint fails atomically.

Call `ontologyAssertions` with `tenant`, `catalog`, `version`, `predicate`, `entity` and `direction`. Use `outgoing` from the subject or `incoming` from the object. Add `revision` to pin transaction time and either `at` for a point lookup or `from` and optional `to` for an effective interval. Coordinates default to a current committed lookup. Returned effective intervals reflect the request and visible endpoints. Set `includeRetracted: true` to include retraction records under history permissions.

The `OntologyAssertions` policy table controls assertion writes, traversal, and individual provenance fields such as `source`, `recordedBy` and `recordingRevision`. Both endpoint rows must be visible under their own relation policies. The `OntologyEndpointKeys` policy table also controls each endpoint's `entityKey`, with `tenant` and physical `table` available for attribute conditions. Historical lookups require current history access to the assertion fields, endpoint rows and keys. Legacy rows keep their existing provenance when mapped as endpoints. A newly recorded assertion can use those rows without assigning them a historical writer.
## Dependency paths and compatibility

Catalog publication records dependencies from properties to their owner classes, relationships to their endpoint classes, and rules to their named terms. Schema adoption records its dependency on the catalog version and every mapped type, property and relationship. The commit indexes each edge in both directions. Earlier publications and adoptions provide the same edges from their immutable records.

A dependency reference has the form `[kind, version, id]`. The request supplies the tenant and catalog. Use the catalog ID for the ID of a `catalog` or `schema` reference. A `consumer` reference identifies a versioned API or workflow contract. A tenant publisher or security administrator registers one edge using `ontologyDependencyRegister` with `from`, `to`, `visibility` and `ik`. Set visibility to `tenant` for catalog readers or `owner` for the registering principal and tenant security administrators. Register the next consumer version to publish new dependencies.

`ontologyDependencyTrace` takes `node`, `direction`, and optionally `revision`, `depth` and `limit`. Follow `forward` from a consumer toward its sources and `reverse` from a term toward its consumers. The response includes the recording revision and paths labeled `resolved`, `unresolved` or `cycle`. Unresolved references or traversal limits set `complete` to false. Current policy applies even at older revisions.

`ontologyDependencyCompatibility` takes `node` and target `version` plus the same revision and traversal limits. It compares the reachable contracts by stable ID. A label change reports `renamed`. A missing declaration or changed type, endpoints, requirement, rule or field mapping prevents compatibility. The response reports whether it could verify the contract under current visibility. It keeps existing consumers pinned to their registered versions.

## Named relationship inference

Each published rule needs a stable `id` and a supported `kind`. A `subproperty` rule uses `child` and `parent` with matching endpoint classes for named inference. An `inverse` rule uses `relationship` and `inverse` with reversed endpoint classes. A `symmetric` or `transitive` rule uses one `relationship` whose endpoints have the same class. A `compose` rule uses `left`, `right` and `result`, with matching intermediate classes and result endpoints. Composition and transitivity intersect the premises' effective intervals.

`ontologyInferences` accepts the same traversal keys and temporal coordinates as `ontologyAssertions`. Each derived edge can carry separate proofs formed from recorded assertion IDs, recording revisions and the published rules. The effective span of a proof is limited to the intersection of its usable premises. The current `OntologyRules` policy controls access to rule declarations and their revision fields. `OntologyInferences` controls visibility of derived edges and their `proofs` field. A hidden assertion or rule removes proofs that require it. A result stays visible if an independently authorized proof supports it.

Raft maintains a versioned derived index by affected predicate in the same commit as the assertion or retraction. The index retains effective spans, rule IDs and asserted recording references. The authenticated read worker re-evaluates candidate proofs with the current policy and endpoint visibility. When a version has no complete index, including before its first qualifying mutation, the reader evaluates that scope directly. The preview evaluator applies finite limits to evidence count, scan work and proof count. Catalog versions pin their own rules and assertions.

## Draft impact preview

Call `ontologyImpactPreview` with `tenant`, `draft`, `revision` and `at` to compare a fully uploaded draft with the publication active at that recording revision. The response includes both model sources, a term and constraint diff, stable ID conflicts, visible stored facts and registered dependency paths. `at` selects the effective instant, while current access policy applies to historical evidence and sources. Repeating the request with the same draft, coordinates and permissions returns the same comparison.

Imported SHACL changes appear in `constraints` with `kind: "shacl"`, a stable shape ID, an `added`, `modified` or `removed` status, and the full `before` and `after` shapes when present. A shape change can appear without a term change. The preview includes visible facts and registered paths for existing classes and relationships referenced by either shape. These facts identify records that may be affected. Use `ontologyValidateSnapshot` to check conformance under a committed version.

For a proposed split, `mapping` can identify candidate replacements. For example, `{"supplier-link":["domestic-supplier","external-supplier"]}` compares the removed relationship and its visible assertions against the two candidate declarations. `limit` bounds evidence and dependency paths. The preview does not publish the draft or activate a consumer.

Relationship or rule changes also compare conclusions over the same visible, recorded premises. The `inferences` list reports additions, removals and changed visible proofs. A committed rule cites its publication revision. A proposed rule cites the draft and revision of its uploaded definition. If the supported reasoning profile or work budget cannot finish the comparison, the response sets `complete` to false.

## Reviewed consumer migration

A publisher who owns a registered consumer can stage its next contract with `ontologyMigrationDraft` and `ontologyMigrationPart`. The manifest identifies `catalog`, `consumer`, `fromConsumer` and `toConsumer` versions, `baseVersion` and `targetVersion` catalog releases, the preview's `baseRevision`, and a `bindings` object mapping old term IDs to selected replacement IDs. For a relationship split, a binding selects the replacement that preserves meaning for that consumer. Compatible dependencies carry forward by stable ID. A workflow or API with a linked consumer dependency migrates each linked contract independently.

An ontology reviewer or tenant security administrator commits `ontologyMigrationReview` after the target schema is adopted. A publisher can then apply the reviewed draft with `ontologyMigrationApply`. RaftDB verifies that the source dependencies and activation still match the reviewed base, then publishes the new dependency set and activation together. The original consumer version and historical reads remain available. Retrying preserves the first `migrationRevision`.

`ontologyMigrationGet` reads an applied draft by `tenant` and `draft`. `ontologyConsumerActivation` reads the last migrated consumer by `tenant`, `catalog` and `consumer`. Both accept an optional `revision` and enforce current access to the registered dependency contract.

## RDF, OWL and SHACL interchange

Set `format` to `jsonld-expanded-v1` or `nquads-v1` when creating an ontology draft. Upload the document as UTF-8 bytes through the usual draft parts. These profiles preserve RDF dataset terms, named graphs, labeled blank nodes, language tags, and exact typed lexical forms. Use absolute IRIs and explicit node references. Expanded JSON-LD input uses arrays and explicit string lexical forms for exact numeric and timestamp literals. Context expansion, nested nodes and RDF collections fall outside this profile. [JSON-LD 1.1](https://www.w3.org/TR/json-ld11/) · [RDF 1.1 N-Quads](https://www.w3.org/TR/n-quads/)

The catalog maps named classes, object and datatype properties with explicit domain and range, subclass and subproperty links, named equivalence, inverse, symmetric and transitive properties. A term gets its catalog ID from the last component of its IRI or its `urn:raftdb:vocab:stableId` annotation. A catalog remembers both mappings across versions and rejects rebinding either side. Each imported OWL equivalence contributes two named hierarchy rules. `ontologyInterchangePreview` returns the proposed definition, IRI bindings and staged SHACL shapes, or a diagnostic for an unsupported statement. Validation and publication remain separate Raft operations. [OWL 2 mapping to RDF graphs](https://www.w3.org/TR/owl2-mapping-to-rdf/)

`ontologyExport` takes `tenant`, `catalog`, `version`, `format` and an optional `revision`. It returns an imported model in either supported format with its publication revision. The representation preserves model-level source references and typed timestamps. Canonical output normalizes statement order and language tag case.

Add `format: "jsonld-expanded-v1"` or `format: "nquads-v1"` to an `ontologyAssertions` traversal to export its visible business assertion slices. The response includes the selected data `revision`, `format`, `profile: "raftdb-assertion-rows-v1"` and `document`. The document has one named graph `urn:raftdb:assertions:<tenant>:<catalog>:<version>` with the pinned traversal scope and `AssertionSlice` records. The `urn:raftdb:vocab:` terms retain stable assertion, subject, predicate and object IDs, the asserted or retracted state, and any visible source, writer and recording revision. The bounds are integer UTC epoch milliseconds under `validFromMillis` and `validToMillis`. The end is exclusive and is omitted for an open interval. Blank nodes identify slices within the document. Their `assertion` literals carry the stable assertion IDs across exports. This read-only dataset preserves bitemporal records for downstream consumers. Catalog draft imports continue to use the model and shape profile.

An assertion RDF export needs current `read` and `export` access to the assertion fields, both endpoint rows and their keys, with `history` also required at explicit historical coordinates or when requesting retractions. A hidden relationship or endpoint leaves no slice. A masked provenance field is omitted. The same 4,096-quad profile limit applies to the whole export. Scope metadata is present even when the caller can export no slices.

### Trusted assertion import

Import a `raftdb-assertion-rows-v1` document into its matching tenant, catalog and active adopted version. The destination must already contain the endpoints throughout each imported interval. Send the `document` string as UTF-8 for N-Quads or serialize the expanded JSON-LD `document` array to UTF-8. Each command requires an idempotency key.

1. Send `ontologyAssertionImportDraft` with `tenant`, `draft`, `catalog`, `version`, `format`, `parts` and the destination data revision in `base`.
2. Send `ontologyAssertionImportPart` with `tenant`, `draft`, zero-based `index` and up to 96 UTF-8 bytes encoded as `hex`. Parts are immutable once staged.
3. Send `ontologyAssertionImportApply` with `tenant` and `draft`. One Raft entry validates and applies every slice, refreshes the affected inference predicates and returns `sourceGraph`, `sourceRevision`, `importRevision` and the number of `slices`. Retry a transport failure with the same idempotency key.

A security administrator or a principal with the `ontology-importer` role needs current `write` permission on `OntologyAssertionImport` for the staged tenant, draft, catalog and version. The draft owner applies the document and needs ordinary assertion write and endpoint access. Raft checks concurrent changes since `base`, verifies stable assertion identities and validates relationship and supported SHACL constraints on the staged result. Each retraction requires a matching live destination assertion for the whole interval. A failure leaves every assertion unmodified.

The profile accepts one named traversal graph, up to 32 slices per document and at most 512 upload parts. Slices for the same assertion ID must be disjoint. Each slice must carry source, writer and recording revision. The current record names the authenticated importer and its destination commit revision. Permitted assertion reads expose the supplied source graph, revision and historical writer separately in `importedProvenance`. Those fields are claims from the supplied document. Extra RDF statements, remote contexts, conflicting datatypes or overlapping slices for the same assertion ID are rejected. The import does not restore source transaction history or carry inferred facts. Broader RDF/OWL/SHACL support and a SPARQL endpoint remain outside this import profile.

`ontologyValidateSnapshot` takes `tenant`, `catalog`, `version`, an effective UTC millisecond `at` and `facts` equal to `asserted` or `entailed`. Optionally pin a committed `revision`. The report identifies the publication and schema revisions, fact scope, number of checked focus entities and any constraint components violated. For a class target, the target class must be the named relationship path's source class. Focus and value classes include instances of named subclasses. Within that class closure, matching entity keys identify the same focus or value. The report counts distinct relationship values at the selected point for bounds from 0 to 64. A report needs unconditional current read and history access to its scoped relations, rules and endpoint keys. When a caller has partial access, the request returns 403 so a missing value cannot appear as a conformance result. [SHACL](https://www.w3.org/TR/shacl/)

Use `sh:targetSubjectsOf` with one declared object property to select subjects that have the named relationship at the pinned point. For example, an order can require an approver only while it has a review link. The target relationship and the constraint path must share their declared source class. The selected asserted or entailed fact scope applies to both relationships, and each subject is checked once per property shape. Atomic graph writes and trusted assertion imports enforce those shapes on the staged asserted graph throughout the edited interval, including when a target link starts or ends. [SHACL subjects-of targets](https://www.w3.org/TR/shacl/#targetSubjectsOf)

Use `sh:targetObjectsOf` with one declared object property to select its referenced objects at the pinned point. The target relationship's range must match the constraint path's source class. For example, each order referenced by a review can require an approver while one or more review links point to it. Each referenced order is checked once per property shape. This profile supports one target selector per node shape. Snapshot reports use the requested asserted or entailed facts. Atomic graph writes and trusted assertion imports evaluate incoming target links on the staged asserted graph. [SHACL objects-of targets](https://www.w3.org/TR/shacl/#targetObjectsOf)

Imported SHACL bounds are published with the model and evaluated by the snapshot operation. It reports zero or two values for an exactly-one shape. `ontologyGraphWrite` also evaluates imported bounds on the staged entity and edge changes before committing. Standalone assertion writes use the relationship's declared `maxTargets` upper bound.

A supported `sh:PropertyShape` may declare up to eight `sh:message` values. Each must be an `xsd:string` or language-tagged string, use a unique language tag, and be no longer than 512 UTF-8 bytes. Validation results return these values as `messages` entries with `text` and `language`; untagged strings use a null language. Messages on `sh:NodeShape`, other literal types, duplicate language tags and oversized text are rejected explicitly. Messages add diagnostics only: they do not change conformance or atomic write enforcement. This is a bounded subset of SHACL's [message feature](https://www.w3.org/TR/shacl/#message), not complete SHACL support.

A property shape may declare one `sh:disjoint` IRI naming another declared relationship path. This bounded constraint requires both paths to have the same declared source class as the shape's focus class. At a snapshot, RaftDB reports `sh:DisjointConstraintComponent` for each common relationship object, with its object key in `value` and the other path in `disjoint`. Atomic graph writes and assertion imports compare the two asserted value sets at every effective boundary and reject a staged overlap. The profile supports one comparison path per property shape; it does not implement full SHACL path expressions or general SHACL conformance. [SHACL disjoint](https://www.w3.org/TR/shacl/#DisjointConstraintComponent)

A property shape on a declared relationship may also use `sh:in` with a finite RDF list of named IRIs. The supported list has at most 64 values, is fully contained in the property shape's graph, and must be a well-formed, acyclic `rdf:first`/`rdf:rest` chain ending at `rdf:nil`. The empty list is valid and permits no relationship values. Literal and blank-node list members, cross-graph list cells, malformed lists, and longer lists are rejected at interchange preview. Snapshot validation reports `sh:InConstraintComponent` for each asserted object outside the exact allowed IRI set; atomic graph writes and assertion imports enforce the same set across effective-time segments. This is a bounded relationship-value profile, not general RDF collection or SHACL support. [SHACL in](https://www.w3.org/TR/shacl/#InConstraintComponent)

A relationship PropertyShape may also declare one `sh:equals` IRI naming another declared relationship path in the same shapes graph. Both paths must have the same declared source class as the shape's focus class. Snapshot validation compares the exact sets of relationship object keys and reports `sh:EqualsConstraintComponent` for every value present on only one path, including the empty-versus-nonempty case. Atomic graph writes and trusted assertion imports enforce set equality at every active half-open valid-time segment and roll back mismatches. Literal, blank-node, undeclared, cross-graph and different-source paths are rejected. This is a bounded named-relationship profile; SHACL path expressions and general SHACL conformance remain unsupported. [SHACL equals](https://www.w3.org/TR/shacl/#EqualsConstraintComponent)

A property shape may declare one `sh:hasValue` on its named relationship path. This bounded profile accepts only an absolute named IRI in the same shapes graph. RaftDB compares that IRI exactly with the relationship object ID: it does not dereference IRIs, expand `owl:sameAs`, or accept literal and blank-node values. Snapshot validation reports `sh:HasValueConstraintComponent` and the required term in `expected` when no matching relationship value is present. Atomic `ontologyGraphWrite` enforces the requirement at every affected half-open valid-time segment and rolls back a transaction that would violate it. This supports one required relationship value per property shape; it is a bounded `sh:hasValue` profile, not full SHACL conformance. [SHACL hasValue](https://www.w3.org/TR/shacl/#HasValueConstraintComponent)

A datatype-property shape may also declare one literal `sh:hasValue` for adopted `xsd:string`, `xsd:decimal` or `xsd:integer` properties. The literal datatype must match the adopted range. Strings compare exactly; decimals and integers use RaftDB's exact typed-scalar comparison, including wide integers and numerically equal decimal lexical forms. Snapshot validation reports `sh:HasValueConstraintComponent` with the observed value when present and the required value in `expected`. Atomic `ontologyGraphWrite` enforces the required value across each affected valid-time segment, including a missing property. Language-tagged, blank-node, other datatype and compound-path values remain unsupported. This is a bounded extension, not general SHACL datatype reasoning.

Supported property shapes may declare one severity IRI: `sh:Info`, `sh:Warning` or `sh:Violation`. An omitted severity defaults to `sh:Violation`. Each validation result exposes its severity as metadata, matching SHACL's `sh:resultSeverity`. Severity does not change `conforms`, validation rules or atomic graph write enforcement. Severity declarations on `sh:NodeShape`, other severity IRIs, literals, multiple values, and declarations outside the same shapes graph are rejected. This is a bounded severity profile, not full SHACL severity conformance; [W3C SHACL severity](https://www.w3.org/TR/shacl/#severity).

Use `sh:qualifiedValueShape` with `sh:qualifiedMinCount`, `sh:qualifiedMaxCount`, or both to count only values in a named class. A qualified shape must contain exactly one `sh:class` in the same shapes graph. For example, an order can have many suppliers while requiring exactly one supplier classified as certified at the selected effective time and recording revision. Duplicate assertions for a supplier count once. Snapshot reports use the requested asserted or entailed relationship facts. Atomic graph writes also check the bound when they stage a change to a related supplier's class membership. Disjoint sibling qualification and other nested constraints remain outside the profile. [SHACL qualified cardinality](https://www.w3.org/TR/shacl/#QualifiedValueShapeConstraintComponent)

A bounded datatype-property shape may declare one `sh:minInclusive`, one `sh:maxInclusive`, or both on a named `owl:DatatypeProperty` path with a matching `sh:targetClass`. The property range and bound literal datatype must both be `xsd:decimal` or both be `xsd:integer`; the latter maps to RaftDB's exact wide integer. Decimal and integer lexical forms are validated and compared as exact decimal strings, never binary floating point. Mismatched bound datatypes, malformed lexical values, relationship paths, and other constraints on these numeric shapes are rejected. The target class must be the property's declared domain; this subset does not support path expressions or target selectors other than that class. Snapshot validation uses the selected valid-time instant and recording revision and returns the offending typed value. Atomic `ontologyGraphWrite` checks each staged temporal row segment and rolls the entire edit back if either inclusive bound fails. RDF model export/import preserves the original shape literals. This is a bounded numeric datatype-property profile, not full SHACL conformance; [SHACL inclusive bounds](https://www.w3.org/TR/shacl/#MinInclusiveConstraintComponent).

A bounded datatype-property shape may declare one `sh:datatype` on a named path to an adopted `owl:DatatypeProperty` whose range is exactly `xsd:string`, `xsd:decimal` or `xsd:integer`. The shape's datatype IRI must exactly match that range; the integer range maps to the exact wide-integer storage type. The declaration may appear alone or with the supported string-length, inclusive numeric-bound or typed `sh:hasValue` facets. It is an explicit RDF/SHACL interoperability declaration over the catalog's type, not a new scalar or an additional schema migration. Snapshot validation uses the chosen valid-time instant and recorded revision and checks each populated value. Missing optional values conform to `sh:datatype`; `sh:minCount` remains supported only on relationship shapes. Atomic `ontologyGraphWrite` validates each staged temporal segment and commits the whole edit or none of it. RDF export/import preserves the datatype declaration. Other XSD IRIs, mismatched ranges, literal or language-tagged datatype terms, relationship paths, path expressions and unsupported combinations are rejected. This is a bounded `sh:datatype` profile, not full SHACL conformance; [SHACL datatype](https://www.w3.org/TR/shacl/#DatatypeConstraintComponent).

A bounded string datatype-property shape may declare one `sh:minLength`, one `sh:maxLength`, or both on a named `owl:DatatypeProperty` path whose range is `xsd:string`, with a matching `sh:targetClass`. Bounds are `xsd:integer` values from 0 through 4096 and the minimum may not exceed the maximum. Length counts Unicode code points in the UTF-8 string, not bytes or UTF-16 code units. Other datatype properties, literal types, relationship paths, path expressions, alternate targets, and constraints outside the documented datatype and string-length profile are rejected. Snapshot validation returns the exact code-point length and offending value at the requested valid-time and recording-revision coordinates. Atomic `ontologyGraphWrite` checks each staged temporal segment and rolls back a write that violates either bound. RDF model export/import preserves the declarations. This is a bounded `sh:minLength`/`sh:maxLength` profile, not full SHACL conformance; [SHACL string-based constraints](https://www.w3.org/TR/shacl/#StringBasedConstraintsComponent).

## Atomic typed graph writes

`ontologyGraphWrite` commits one to eight entity and relationship edits in a single Raft command. Supply the catalog scope, the active `schemaRevision`, your `dataRevision`, an idempotency key `ik`, and the edits. The optional UTC millisecond coordinates `from` and `to` form one half-open effective interval shared by the edits. `from` defaults to recording time. A shared `source` is required for edge edits. The existing Raft command size limit applies after authentication and timestamping.

```json
{
  "op": "ontologyGraphWrite",
  "tenant": "A",
  "catalog": "purchasing",
  "version": "v1",
  "schemaRevision": 30,
  "dataRevision": 41,
  "ik": "purchase-001",
  "from": 0,
  "source": "urn:order:001",
  "edits": [
    ["create", "order", "order-1", {}],
    ["create", "supplier", "supplier-1", {}],
    ["connect", "supplied-by", "order-1-supplier", "order-1", "supplier-1"]
  ]
}
```

Entity edits name the class, original entity key and a map from property IDs to values. Use `correct` to update fields on an existing interval. Omitted properties retain their existing values and explicit `null` clears an optional field. Edge edits name the predicate, assertion ID, subject key and object key. Use `disconnect` to retract that assertion for the requested interval.

The active schema and the affected entities and assertion sets are checked against the supplied revisions. Unrelated commits can advance while a writer prepares a request. The state machine stages entities, then disconnections, then connections. It reuses the ordinary schema, reference and authorization checks and evaluates imported SHACL bounds on the affected asserted graph at every effective boundary in the staged interval. A failed edit or bound rolls back the full command. Repeating the same request and idempotency key returns its original receipt.


