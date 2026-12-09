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
