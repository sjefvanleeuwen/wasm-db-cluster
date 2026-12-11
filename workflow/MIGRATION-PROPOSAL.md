# Live workflow migration: first implementation proposal

This document specifies the first bounded Phase 6.10 increment. The read-only preview is implemented in the migration preview implementation branch. It does not change a case; reviewed and atomic migration apply remains future work.

## Scope

Start with a read-only preflight for a live case running a published linear event graph. The preview proves that an explicit step mapping is safe under the current committed case checkpoint. It does not change the case, publish a workflow, or claim compatibility for BPMN token programs, dynamic bindings, subprocesses, or arbitrary ontology evolution.

A later increment can add separate-author/reviewer approval and an atomic migration event. That write must repeat every check at its commit fence; a successful preview is never an authorization token.

## Proposed request

workflowMigrationPreview is a read operation with this bounded body:

```json
{
  "op": "workflowMigrationPreview",
  "tenant": "tenant-id",
  "instance": "case-id",
  "definition": "process-id",
  "fromVersion": "v1",
  "toVersion": "v2",
  "expectedInstanceRevision": 18,
  "expectedDataRevision": 420,
  "at": 1796947200000,
  "steps": {
    "CheckSupplier": "CheckVendor",
    "Approve": "Approve"
  }
}
```

The implementation should allow at most 24 mappings and a bounded graph traversal (at most 256 steps and 512 edges). It rejects duplicate target steps and unknown fields. Limits are part of the API contract and must be tested at and above their boundaries.

## Preview rules

1. Read the current case at one selected Raft data revision and the requested valid time. Require the caller to have complete read access to the case fields used by the preview.
2. Compare the current case's definition, version, instance revision, and data revision with the request. Any mismatch returns ready=false with the generic code stale-case-checkpoint; it must not return a partial mapping or protected current values.
3. Require both immutable workflow versions to be published and fully visible under current policy. Denied or masked fields yield a generic unavailable/incomplete result without definition IDs, case counts, or dependency details.
4. Support only the current linear-event-graph-v1 profile for this increment. Reject token-program and unknown profiles as unsupported.
5. Starting at the case's active step, traverse the source graph's reachable steps. Require an explicit mapping for the active step and each reachable step that carries a bound task. Every mapped destination must be reachable from the mapped active step in the target graph, with unique destination IDs.
6. For an unmapped unbound step, require the same step type and the same outgoing signal labels in source and target. For a bound task, require the complete normalized task binding and ontology pin to match. This first increment deliberately rejects changed task or ontology contracts; explicit relationship/contract transformations need a later reviewed mapping format.
7. For every reachable target bound task, require a corresponding mapped source task. Cycles terminate through a visited set. Exceeding any traversal limit returns an incomplete/unsupported result.

A ready response includes only the authorized source and target pins, the mapping, the observed Raft revision, and the checkpoint revisions used for the decision. A not-ready response uses a stable generic issue code. It must not expose hidden field names, IDs, counts, or whether a protected object exists.

## Follow-on apply contract

The later write operation must be independently authorized and reviewed. It must re-read the case and both workflow versions at the apply transaction's previous revision, recompute compatibility, compare both expected revisions again, and append one atomic migration transition. The event records source and destination pins, mapped old/new active steps, author, reviewer, and the checkpoint fence. Retrying the same authorized request is idempotent; a different request for the same migration ID conflicts. The target version applies only to decisions after the migration event. Earlier decisions retain their original definition, ontology, operation, and evidence pins.

## Acceptance cases

- A compatible v1 case previews as ready with a complete explicit mapping; preview leaves the case and event journal unchanged.
- A case at the wrong source definition/version, instance revision, or data revision previews stale and exposes no protected state.
- A corrected fact committed after the caller's checkpoint changes data revision and makes that old preview request stale.
- A missing active-step mapping, an unreachable target, duplicate targets, changed signal labels, changed task binding, or changed ontology pin is not ready.
- A target with a reachable bound task that has no source mapping is not ready.
- A cyclic graph terminates deterministically; the traversal and mapping boundary pass, and one above each boundary fails safely.
- Token-program and unknown workflow profiles return unsupported/incomplete without attempting migration.
- Tenant isolation, field masks, history grants, and revoked definition access suppress identifiers and all mapping detail.
- A ready preview remains read-only. A later apply acceptance must separately prove author/reviewer separation, stale recheck at commit, one atomic migration event, idempotent retry, and unchanged earlier decision evidence.

## Implementation boundary

The historical migration prototype targets an older workflow schema and uses helpers not present in the current workflow runtime. It is reference material only; current behavior is governed by the implementation and acceptance tests in the current branch.
