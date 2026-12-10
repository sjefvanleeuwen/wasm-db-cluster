# Temporal relational algebra — phase 3 increment

TemporalAlgebra is independent of SQLite and query language. A trusted scan provider returns row values plus half-open validity intervals. All scans share one transaction-time revision and either one valid-time instant or a bounded/unbounded valid interval. The secured gateway supplies filtered and column-restricted scans before any computation. A raw scan helper exists for trusted operators and tests only.

Supported AST operators: scan (with optional alias), filter (typed comparisons, boolean combinations), project (field aliases), inner equijoin (hash index and validity intersection), union (set union/coalescing), difference (interval subtraction), coalesce, group (count/sum/avg/min/max over snapshot or validity-boundary sweep), traverse (bounded cycle-free directed path enumeration with validity intersection). Snapshot output represents the selected instant as a one-millisecond interval. Interval group results omit spans with no active rows. Joins preserve bag multiplicity; union/difference/coalesce use temporal set semantics. NULL comparisons do not match (use isNull). This is a documented structured algebra, not a claim of full SQL three-valued logic or SQL compatibility.

```javascript
const plan = {
  op: 'group',
  input: {
    op: 'join',
    left: {op:'scan',table:'customers',alias:'c'},
    right: {op:'scan',table:'orders',alias:'o'},
    on:[{left:'c.id',right:'o.customerId'}]
  },
  by:['c.name'],
  measures:[{fn:'sum',field:'o.amount',as:'total'}]
};
gateway.query(sessionToken,plan,{mode:'interval',from:0,to:100000});
```

Queries have plan-depth, node-count, result-row and operator-work limits. These are basic safeguards, not a complete resource sandbox. Remaining phase 3 work: temporal foreign-key/coverage constraints at mutation time, richer predicates and SQL null semantics, outer/anti joins, cost-based optimization, indexed pushdown, streaming execution and query-language compilation. Eleven initial algebra tests cover boundaries, joins, interval sets, aggregation, historical revisions, graph traversal and invalid plans.

## Columnar temporal grouping

Use the shared C++ plan operator `columnarGroup` with snapshot and interval queries in the native, Wasmer or unified browser runtime. The authenticated query API applies current row and column policy before grouping historical or current facts. The operator reads the requested revision and valid time and keeps its working state in memory for the duration of the query.

```json
{
  "op": "columnarGroup",
  "input": {"op": "scan", "table": "sales"},
  "by": ["region"],
  "measures": [
    {"fn": "count", "as": "orders"},
    {"fn": "sum", "field": "amount", "as": "total"}
  ]
}
```

`by` may be empty for a global aggregate. Use up to 16 scalar group fields and 16 measures. Supported measures are `count`, `sum`, `avg`, `min` and `max`. Field-based measures skip nulls. `count` without a field counts rows. Snapshot groups appear in first-input order. Interval results use half-open slices, omit gaps with no input rows and coalesce adjacent equal results. Use `sort` to choose an output order.

The operator accepts up to 50,000 input rows, 10,000 groups and 4 MiB of encoded distinct group keys. An interval group is capped at 10,000 input slices, and results and interval work share the existing query kernel limits.

## Snapshot window functions

The shared C++ `window` operator appends fields to authorized snapshot rows. Give `partitionBy` zero to 16 scalar field names, `orderBy` one to 16 keys in the existing sort format, and `measures` one to 16 unique output aliases.

```json
{
  "op": "window",
  "input": {"op": "scan", "table": "sales"},
  "partitionBy": ["region"],
  "orderBy": [{"field": "saleTime", "direction": "asc"}],
  "measures": [
    {"fn": "row_number", "as": "sequence"},
    {"fn": "sum", "field": "amount", "as": "runningTotal"}
  ]
}
```

Ranking supports `row_number`, `rank` and `dense_rank`. Ties follow stable input order for `row_number`. `rank` and `dense_rank` give tied rows the same rank. Aggregate frames leave ranking unchanged. Window ordering controls the calculation and the output retains input order. Use an outer `sort` to order the result.

The default aggregate frame runs from the first row in the partition through the current row. An explicit `frame` has a `unit`, `start` and `end`. For example, `"frame": {"unit":"rows","start":-2,"end":1}` includes two preceding rows, the current row and one following row when those rows exist in the partition.

- `rows` counts ordered rows. `groups` counts groups tied across the full `orderBy` list. Both use integer offsets from −10,000 to 10,000.
- `range` uses numeric distance in the direction of the sort. A nonzero finite offset requires one numeric or nullable numeric order key. A zero offset includes the current peer group and supports multiple order keys. For a null current key, finite bounds use the null peer group.
- All three units accept `"unboundedPreceding"` as the start and `"unboundedFollowing"` as the end. Both bounds are inclusive. Frames are clipped to the partition, and a frame can be empty. On an empty frame, `count` returns zero and other aggregates return null.

The operator accepts up to 10,000 input rows and 4 MiB of encoded distinct partition keys. Framed aggregates combine bounded blocks of authorized input. The original running frame preserves left-to-right accumulation.

## Standalone analytical materialized views

The trusted standalone operator can persist a query result from an explicit revision and valid-time context. Use the same commands with the native executable or after the database path in the Wasmer launcher.

| Command after `raftdb-local DB` | Behavior |
|---|---|
| `view-refresh-snapshot NAME REV VALID_AT PLAN_JSON` | Build or refresh a snapshot result |
| `view-refresh NAME REV FROM TO PLAN_JSON` | Build or refresh an interval result, with `null` for an open end |
| `view-read NAME REV` | Read the materialized result when its source revision matches |
| `view-drop NAME REV` | Remove the materialization when its source revision matches |

Refresh keeps the plan and valid-time context fixed for a view name and atomically replaces the result at the same or a newer revision. A failed refresh preserves the previous result. To use a different definition, use a new name or drop the existing view explicitly. The database stores up to 128 views and 64 MiB of encoded definitions and results, with at most 4 MiB per result. The materialization does not advance the authoritative revision. Views are available through the standalone trusted operator, outside the browser and authenticated Raft query path.

## Authenticated materialized views

Publish a view definition as a temporal row in `MaterializedView` using the existing authenticated `secWrite` path. Its entity key is the view name. The row contains `tenant` and either a `plan` or a restricted `select` with optional `params`. Grant the intended principals read and history permissions on the definition and the data it queries.

For example, the `sales` definition may have the value below.

```json
{"tenant":"A","select":"SELECT COUNT(*) AS n, SUM(amount) AS total FROM orders"}
```

Send a named snapshot query to `POST /v1/execute`. Both coordinates are explicit, so the definition and input data are read at the same transaction revision and valid-time instant.

```json
{"op":"query","view":"sales","revision":42,"at":1000}
```

For an interval, replace `at` with `from` and `to`. Use `null` for an open end. One definition must cover the entire requested interval. If the definition changes within that window, query each applicable interval explicitly.

Every request commits the normal read fence. The leader checks current access to the definition and uses the caller's current identity and rules to scope result reuse. When a result is absent, it runs the plan with policies applied to each source scan. A result includes the view name, source revision, rows, and `cacheHit`.

Definitions follow normal Raft replication and snapshots. Each leader holds up to 16 results and 4 MiB of encoded cache data in memory. A name resolves again at its requested revision after failover or restart, and a leader can recompute the result from committed data. Named views are available through the query operation.

## Temporal ontology inference

`ontologyClosure` follows a hierarchy of class or property terms over the selected transaction revision and valid time. Use `kind: "type"` with assertions containing `entity` and `type`. For semantic relationships, use `kind: "relationship"` with assertions containing `source`, `predicate` and `target`. The hierarchy plan returns `child` and `parent` in either mode. Terms are nonempty strings of at most 256 bytes.

```json
{
  "op": "ontologyClosure",
  "kind": "type",
  "input": {"op": "scan", "table": "assertedTypes"},
  "hierarchy": {"op": "scan", "table": "subclasses"}
}
```

For example, an assertion of `car type ElectricVehicle` and valid rules `ElectricVehicle → Vehicle` and `Vehicle → Asset` give the car all three types during the time when both rules apply. Derived intervals intersect the assertion and every rule along the path. Identical facts are coalesced across overlapping and adjacent intervals. Asserting a relationship with a subproperty derives the parent property for the same source and target.

Current row and column policy is applied to both input plans before inference in the authenticated runtime. Cycles terminate through deduplication, and an inference query is limited to 10,000 intermediate facts and one million edge visits.


## Phase 3 extensions
Left outer temporal join and anti join preserve unmatched portions of the left interval; outer join requires an explicit list of right-side fields for NULL extension. Comparisons with NULL yield unknown; NOT and boolean combinations preserve three-valued logic, and filtering retains true only. Inner equijoins choose the smaller input as their hash build side; output ordering is unspecified. The conservative plan optimizer removes duplicate coalescing without pushing predicates across authorization boundaries. This is initial cost-aware execution, not a full cost-based optimizer.

TemporalConstraint is a reserved, replicated relation. A security administrator can install a named temporal foreign-key rule with child/parent relation names, composite field lists and tenantScoped (default true). Every non-null child key must have continuous matching parent coverage across its entire valid interval at the latest transaction revision; adjacent parent intervals can jointly satisfy coverage. Missing fields are invalid, NULL references are optional, and tenant-scoped matches cannot cross tenants. Every application mutation is checked in a savepoint, so a failed constraint rolls back data/policy changes but retains the deterministic rejected command receipt. Constraints themselves are versioned, compacted and recovered. This implementation scans relevant relations with work caps; indexed pushdown, cascading actions, uniqueness of referenced business keys, query-language compilation and richer optimization remain outstanding.


## Uniqueness and query execution increment
A security administrator can install a named temporal uniqueness constraint using setConstraint(token,key,{kind:'unique',table:'customers',fields:['email'],tenantScoped:true}). Composite keys are supported. Non-null tuples cannot overlap in valid time at the same knowledge revision; adjacent periods and independent tenants are allowed. NULL keys are optional. Constraints are validated on installation and every committed mutation using the existing atomic integrity savepoint. Rejected changes preserve prior history.

Intersection returns matching tuples over intersected valid intervals with temporal set semantics. Semi join returns each left tuple over the union of matching right validity spans without multiplying it by right-side matches. Repeated identical scans are cached only inside a single execution/revision, after authorization, with an aggregate scan-row budget. explain(plan) executes the optimized plan and returns actual scan/cache counts and output cardinality, not a cost prediction. This remains a bounded in-memory execution engine, not a full streaming or cost-based optimizer.


## Indexed scans and bounded cursor execution

TemporalStore.scanFacts returns a synchronous iterator over a fixed bitemporal revision. Snapshot and interval queries share the same parameterized SQL construction. Key-specific scans use an explicit entity_key equality rather than an optional OR predicate, allowing SQLite to seek the existing compound temporal_lookup index. explainScan uses SQLite EXPLAIN QUERY PLAN for trusted diagnostic use. SQL.js and native SQLite providers implement cursor iteration; other providers may use the materializing fallback.

A scan AST may specify an optional entity key. Query-local scan cache keys include this selector. A limit operator can consume a cursor through a pipeline of scan, filter, project and nested limit operators, stopping and closing it when enough authorized rows have been produced. Secured scans filter rows and columns before yielding any values; no cursor is exposed outside the gateway. All execution is synchronous inside the pinned read context. Joins, grouping and other blocking operators still materialize bounded inputs, and a full cost-based optimizer, broader index pushdown and fully streaming joins are outstanding. Plan execution counts, rather than raw unauthorized cardinalities, are exposed only through trusted explain tools.


## Streaming joins and SELECT compilation

Current revision scans use the current-version partial index predicate; historical scans retain transaction-time visibility predicates and can use the added historical span index. Key equality remains explicitly parameterized. No arbitrary user predicate is pushed ahead of policy evaluation. SQLite chooses the index for a particular query.

When a limit is above a supported pipeline, an inner join can build a bounded hash table from the authorized right input and stream the left input, intersecting each matching interval and stopping/closing the probe cursor at the result limit. This is a bounded build-side join, not a fully external-memory or symmetric streaming join. Output ordering without an explicit ordering operator is not contractual. LIMIT 0 does not consume any rows.

The small compileTemporalSelect(sql, params) grammar produces the existing structured algebra AST for SELECT columns, FROM, explicit AS aliases, inner JOIN with field equality, WHERE comparisons with bound parameters (and IS [NOT] NULL), AND, and LIMIT. Execute the result via the same secured query endpoint, passing temporal selectors as query options. The compiler does not execute SQL, and rejects DML, comments, multiple statements, unbound literals, unsupported clauses and surplus parameters. Join ON fields must be written in left-input/right-input order. This subset is not general SQL, SPARQL or full SQL type coercion. No full cost-based optimizer, arbitrary field index pushdown, cascade actions or query-language compatibility is claimed.


## Adaptive multi-relation planning and richer SELECT

The joinGraph AST takes two to eight explicitly aliased scan inputs and equality edges connecting aliases. It validates connectedness and join fields on authorized input rows, estimates equality-key pair counts using query-local frequency tables, picks a connected pair with the lowest estimated build/probe/pair work, and re-estimates each subsequent join against the actual intermediate. Every edge between the joined set and a new relation is applied, including cycle edges. Actual joins retain bag semantics and intersect half-open valid intervals. Output field order is canonical; row order is unspecified without sort. Trusted explain() reports chosen order, estimated pairs and actual intermediate sizes. These estimates are based only on authorized materialized inputs at the pinned revision, not raw database statistics. This is a bounded greedy/adaptive planner, not exhaustive dynamic programming, external-memory execution, or a full cost-based optimizer. Three or more explicitly aliased SELECT joins compile to joinGraph; two-way and other joins retain the existing plan.

Interval aggregation now sweeps sorted start/end events with an active set instead of rescanning every fact at every boundary. End events precede starts at the same instant. Numeric aggregates are recomputed over the active rows in stable order, preserving prior floating-point semantics; dense overlaps still have a work cap. This substantially improves sparse histories but is not a claim of measured production throughput.

The restricted SELECT compiler now accepts DISTINCT, GROUP BY, COUNT/SUM/AVG/MIN/MAX (explicit AS alias required for each aggregate), and ORDER BY projected fields with ASC/DESC and optional NULLS FIRST/LAST. Default NULL ordering is last; mixed scalar types use boolean/number/string ordering. A group without aggregates uses temporal set coalescing. SELECT DISTINCT coalesces identical tuples across adjacent/overlapping valid intervals. Grouped interval results are time segments, not ordinary SQL bag-only aggregation. ORDER BY orders result segments; LIMIT counts result segments, not time durations. No arbitrary literals, DML, HAVING, OFFSET, complete SQL grammar, or SPARQL compatibility is claimed. No user field predicates move before authorization.

The phase 2 security feature freeze remains in place. All existing security tests continue to run. The next phase 3 tasks are larger-scale execution, more selective indexed attribute access that preserves policy semantics, temporal cascading constraints and additional language adapters.


## External-memory execution increment

A trusted native host may pass engineOptions.spillFactory and spillOptions to NativeSecurityGateway. The algebra can use an external stable merge sort and a partitioned temporal inner equijoin in place of their in-memory implementations. A workspace is query-local and implements append(bucket,row), read(bucket) as an iterator, and close(). Native EncryptedSpillWorkspace writes individually authenticated AES-256-GCM records to private temporary files, using an ephemeral workspace key and associated data binding each bucket and sequence. A byte quota and bucket quota are enforced. Query completion, early LIMIT termination and failures close cursors and delete workspace files. Abrupt process termination may leave encrypted temporary files requiring operational cleanup; encryption keys are not persisted. No remote or shared spill service is implemented.

External sort buffers at most runRows input rows per sorted run (default 256); the merge maintains one current row per run, bounded by maxRuns. It preserves stable ties and existing scalar/NULL comparison semantics. The external join partitions both authorized inputs by canonical equality keys. Each right partition is processed in blocks of runRows, with a left partition scan per block; skew therefore increases work rather than unbounded build-side memory. NULL/non-scalar keys do not join. Interval intersection and bag multiplicity are unchanged. Output order is unspecified without an explicit sort. Both operators have input and work limits; final results still have the existing 10,000-segment cap unless LIMIT produces fewer. Multi-relation adaptive join graphs and aggregations still use bounded materialized state. Not all plans or inputs can stream: blocking subplans are materialized. Limits count rows, not process RSS; individual spill records also have a byte cap. No claim of unlimited database size, external-memory execution for all operators, or benchmarked production throughput.

Only already-authorized values enter the spill operators, with no raw fact metadata or masked columns. The optional spill configuration is controlled by the trusted host, not request payloads. The browser continues to use the original in-memory path; a memory workspace mock verifies algorithm semantics on both SQLite providers. Native integration separately tests actual encrypted files, tamper detection, quota enforcement, 12,000-row synthetic sort and join, and the secured HTTPS query path. Indexed attribute predicates, temporal cascading constraints, deeper optimizer improvements and phase 4 remain future work.


## Indexed scalar attributes and delete cascades
The derived temporal_attributes table indexes scalar JSON properties with type-aware equality. SQLite triggers populate it on version insertion, including snapshot restore, and remove entries for same-transaction discarded versions. A scan AST may specify attribute:{field:'name',equals:'value'}. The secured path applies current policy and checks that the matching attribute is visible before yielding the row; missing or hidden fields never match. Export also requires export rights to that attribute. This is explicit equality selection, not automatic arbitrary predicate pushdown; timing side channels are not eliminated.

Foreign-key constraints may opt into onDelete:'cascade'. Only all-delete generic temporal batches activate cascades; the engine removes uncovered portions of dependent intervals recursively, within the same Raft/SQLite transaction, preserving prior transaction-time history. Alternative parent coverage is preserved. Derived deletes require existing child write rights on secured commands. Managed SQL tables, legacy inventory, mixed writes, explicit child changes needing additional cascading, and more than 256 derived mutations or 64 passes are rejected conservatively. New orphan inserts are never silently removed. Default remains restrict. No SET NULL or UPDATE CASCADE semantics yet.


## External grouping, multi-relation planning and benchmarks
Native spill mode now externally sorts group keys and interval events. Snapshot aggregates use constant per-group measure accumulators; interval aggregates use an active set bounded by maxActiveRows (default 4096). Interval ends are processed before starts, and equal adjacent output segments coalesce. Dense overlaps may exceed the explicit quota; arbitrary-size active sets are not implemented. Multi-relation spill mode computes authorized cardinalities and bounded first-64-row samples, then uses a connected left-deep subset dynamic program (up to eight inputs) with estimated equality selectivities. It executes the chosen nested joins via the spill operators, with bounded query/partition work and result limits. Sample bias and correlation may affect estimates; this is not a globally optimal planner or a bushy join search. The in-memory adaptive planner remains unchanged. The benchmark script measures elapsed time and operator buffer counts for synthetic 12,000-row inputs on actual encrypted disk; it is not a distributed throughput or process RSS benchmark. See CI logs for measured results. Phase 2 remains parked. Phase 3 development targets are implemented in bounded form, pending full CI verification; advanced SQL cascade actions, general range predicates, external-memory support for every operator and production-scale performance validation remain future hardening.
