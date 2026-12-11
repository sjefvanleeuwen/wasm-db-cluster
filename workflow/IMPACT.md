# Workflow impact reports

`workflowImpact` traces a changed ontology property or rule through the published, version-pinned task bindings to live workflow cases. It is a read-only query.

```json
{
  "op": "workflowImpact",
  "tenant": "A",
  "catalog": "procurement",
  "node": ["property", "v1", "order-total"]
}
```

The engine scans committed workflow definitions for the selected tenant and catalog. It considers the immutable ontology pin and task bindings recorded at deployment. A task matches when it binds the selected property as an input or output, or binds the selected rule. The ontology dependency graph is also followed in reverse, so a bound rule or property reached through a registered dependency can be reported.

Each definition path names the affected task step and definition revision. The report then reads active, nonterminal cases for those definitions at the same committed Raft fence. It returns each authorized case's version pin, current step, event revision, and whether it is at, can reach, or cannot reach an affected step in the pinned workflow graph. This identifies running cases that remain on older ontology versions without changing those versions or the cases.

The response includes `checkpoint`, `freshness`, and `coverage`. With no historical coordinates, `freshness.status` is `current`; setting `revision` or `at` labels the report `historical`. `coverage.complete` is true only when the dependency traversal and bounded definition, case, and result scans complete without issues. An exceeded bound or an unregistered definition binding is listed in `coverage.issues`. Coverage is scoped to definitions, cases, and external engine registrations the caller is authorized to read. A registration hidden by row policy is omitted without a per-engine issue; `coverage.externalEngines` reports `visible-registered` or `none-visible` within that authorized scope. Registered BPMN token programs are matched against active work restored from the authoritative journal checkpoint at the selected revision. If no impacted task is active, the report checks each active BPMN work element against the compiled control-flow graph, starting after that element. `position` is `can-reach-affected-step` if any active element has a supported path, `cannot-reach-affected-step` if all have complete negative results, and `unknown` when the path depends on unsupported dynamic semantics or exceeds `caseDepth`. `activeStepReachability` gives the result per element. The bounded `caseDepth` defaults to 64 and accepts values from 1 through 256; cycles are tracked by visited node and certainty state. Single-start embedded subprocess scopes are traversed on entry and return to the parent flow after a nested end. Boundary events, call activities, multi-start scopes, dynamic gateways, and unknown executors stay unknown and make coverage incomplete. Token packages without deployment-time ontology bindings, dynamic control-flow paths, and external engine cases remain incomplete.

External engine identifiers are unique within each tenant. External engines can register a checkpoint source with `workflowEngineRegister`. A security administrator binds an engine ID to an authenticated Raft identity subject, tenant, catalog, and policy-selected `maxCheckpointAge`. Only that authenticated subject can submit `workflowEngineCheckpoint`; the write must match the registered scope and advance its sequence. Exact same-sequence replays are idempotent, while sequence regression or changed content at an existing sequence is rejected. A forward sequence gap is retained and classified as incomplete.

At the selected Raft fence and valid-time coordinate, the report lists registered external checkpoints as `absent`, `stale`, `current`, or `incomplete`. Staleness uses the registration's `maxCheckpointAge`. Feed checkpoint metadata includes a source revision, detail digest, counts, and explicit dependency, definition, and case completeness flags. The current increment reports freshness and completeness metadata only: it does not yet project external definitions, dependency paths, or individual running cases. A fresh aggregate checkpoint therefore still adds `external-engine-impact-details-unavailable` and keeps overall coverage incomplete.

The request requires an ontology reader, author, reviewer, publisher, or administrator in the tenant. Current `WorkflowDefinition` and `WorkflowCase` read and history policies still filter each returned record. A caller cannot infer protected case contents from this report.

This operation is an initial impact projection. It does not migrate running cases, rewrite historical decisions, or change a deployed definition's ontology pin. See [Phase 6.9 in the roadmap](../ROADMAP.md#bpmn-designer-and-workflow-integration) for remaining dependency and checkpoint coverage.

