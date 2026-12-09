# RaftDB development roadmap

Security-first, provider-neutral, temporal-by-default architecture. Keep core and frontend CI independent. Every feature requires tests; do not promote a build with failing checks.

| Phase | Deliverable | Status |
|---|---|---|
| 1 | Stabilize Raft, SQLite, persistence, snapshots and temporal SQL; verify native, WASM and browser pipelines | Core, cross-process persistence and browser deployment passed (118 tests/provider) |
| 2 | Identity provider, RBAC, ABAC, row/column and tenant policies, temporal grants, audit, secure execution boundary; authenticated transport and production host | 118-test baseline and native HTTPS failover/idempotency passed; failover client, local principal quotas and reloadable mounted key provider added; latest CI pending |
| 3 | Language-neutral temporal relational algebra: selection, projection, interval joins, union/difference, grouping, graph traversal, integrity, planner | 118-test baseline passed; current/history indexes, streaming join under limit, and restricted SELECT-to-AST compiler added; latest CI pending |
| 4 | Analytical provider, temporal OLAP, window functions, cubes/materialized views, forecasting and scenario analysis | Planned |
| 5 | Temporal SPARQL and ontology engine, semantic relationships and inference | Planned |
| 6 | Governed AI agents, tool access, decision provenance and temporal context | Planned |

## Rules
- Authorization is evaluated at current policy time and policy revision, independently of historical data query time. Auditors may inspect old policies only under current authorization.
- Deny by default, explicit deny overrides allow. No unfiltered SQL, analytics or exports through secured execution paths.
- Browser demos are not a security boundary: the browser owner can inspect memory and bypass JavaScript. Production must enforce policies in a trusted process with authenticated identity and network providers.
- Raft log order is authoritative; deterministic state-machine writes only after quorum. Preserve full temporal history across snapshots.
- Keep provider interfaces stable, test both native SQLite and SQL.js WASM, and test browser integration. Keep unimplemented production guarantees explicit.

## Acceptance checkpoints
1. Full existing core and filesystem suites pass, then Pages browser checks.
2. Policy changes and temporal permissions are reproducible; tenant/row/column enforcement before joins or aggregates; audit and denial tests. Authentication, storage security and authenticated transport require separate production verification.
3. Query AST supports snapshot and interval semantics with explicit half-open boundaries, deterministic joins and grouping, and tests for time travel and policy isolation. Optimizer and temporal referential integrity follow the initial algebra.
