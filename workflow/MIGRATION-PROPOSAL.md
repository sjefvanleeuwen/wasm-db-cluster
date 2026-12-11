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
  "steps": {
    "CheckSupplier": "CheckVendor",
    "Approve": "Approve"
  }
}
```

The current workflow runtime caps a published definition at 24 steps and 24 outgoing signals per step. The preview accepts at most 24 mappings, visits at most 24 steps, and traverses at most 512 edges. The 512-edge preview ceiling is deliberately below the runtime's theoretical 576-edge maximum. The preview rejects duplicate target steps and unknown fields. These limits are part of the API contract.

## Preview rules

1. Read the current case at the gateway's current valid time and one selected Raft data revision. The caller cannot select a historical valid time for a live migration preview. Require complete read access to the case fields used by the preview.
2. Compare the current case's definition, version, instance revision, and retained case dataRevision checkpoint with the request. expectedDataRevision is the case state's event tx_from value, not the read fence revision. A different secFence/read revision alone does not stale the preview. Any case checkpoint mismatch returns ready=false with the generic code stale-case-checkpoint; it must not return a partial mapping or protected current values.
3. Require both immutable workflow versions to be published and fully visible under current policy. Denied or masked fields yield a generic unavailable/incomplete result without definition IDs, case counts, or dependency details.
4. Support only the current linear-event-graph-v1 profile for this increment. Reject token-program and unknown profiles as unsupported.
5. Starting at the case's active step, traverse the source graph's reachable steps. Require an explicit mapping for every reachable source step. The mapping is one-to-one, and its destinations must equal the complete target reachable subgraph from the mapped active step. This first increment requires the mapped graph topology and signal labels to match exactly.
6. For each mapped bound task, require the complete normalized task binding to match after applying the step mapping, and require the complete ontology pin to match. The current graph format has no separate step-type field, so topology and signal labels are the compatibility contract. This first increment deliberately rejects changed task or ontology contracts; explicit relationship/contract transformations need a later reviewed mapping format.
7. For every reachable target bound task, require a corresponding mapped source task. Cycles terminate through a visited set. Exceeding any traversal limit returns an incomplete/unsupported result.

A ready response includes only the authorized source and target pins, the mapping, observedRevision (the selected Raft read revision), and the case checkpoint revisions used for the decision. The checkpoint dataRevision remains the event tx_from value from the live case state. A not-ready response uses a stable generic issue code. It must not expose hidden field names, IDs, counts, or whether a protected object exists.

## Follow-on apply contract

The later write operation must be independently authorized and reviewed. It must re-read the case and both workflow versions at the apply transaction's previous revision, recompute compatibility, compare both expected revisions again, and append one atomic migration transition. The event records source and destination pins, mapped old/new active steps, author, reviewer, and the checkpoint fence. Retrying the same authorized request is idempotent; a different request for the same migration ID conflicts. The target version applies only to decisions after the migration event. Earlier decisions retain their original definition, ontology, operation, and evidence pins.

## Acceptance cases

The current native integration acceptance covers:

- A compatible v1 case previews as ready when its active step is renamed in a topology-preserving v2 mapping; the case and event journal remain unchanged.
- Wrong expected instance or case dataRevision checkpoint returns only the generic stale-checkpoint result; repeating the preview across read fences preserves readiness.
- A later committed workflow transition changes the case checkpoint and makes the old preview stale.
- A missing mapping, an unreachable destination, duplicate destinations, and more than 24 mappings are rejected safely.
- Masked workflow definition or case fields make the preview unavailable without exposing mappings; a different tenant is denied.
- A ready preview remains read-only.

The implementation has visited-set cycle termination and hard traversal bounds (24 nodes, 512 edges). Native acceptance covers the 24-node/24-mapping maximum, an exact 512-edge cyclic graph, 513-edge fail-closed behavior, and rejection of a 25-node definition. Unsupported token profiles and changed task/ontology binding rejection remain additional preflight coverage before Phase 6.10 is complete. The eventual apply acceptance must separately prove author/reviewer separation, stale recheck at commit, one atomic migration event, idempotent retry, and unchanged earlier decision evidence.

## Implementation boundary

The historical migration prototype targets an older workflow schema and uses helpers not present in the current workflow runtime. It is reference material only; current behavior is governed by the implementation and acceptance tests in the current branch.
