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
