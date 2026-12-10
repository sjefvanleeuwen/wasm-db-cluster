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

The response includes `checkpoint`, `freshness`, and `coverage`. With no historical coordinates, `freshness.status` is `current`; setting `revision` or `at` labels the report `historical`. `coverage.complete` is true only when the dependency traversal and bounded definition, case, and result scans complete without issues. An exceeded bound or an unregistered definition binding is listed in `coverage.issues`. Coverage is scoped to definitions and cases the caller is authorized to read. BPMN token programs and external engine cases are currently reported as unsupported or unregistered coverage, not silently counted as complete.

The request requires an ontology reader, author, reviewer, publisher, or administrator in the tenant. Current `WorkflowDefinition` and `WorkflowCase` read and history policies still filter each returned record. A caller cannot infer protected case contents from this report.

This operation is an initial impact projection. It does not migrate running cases, rewrite historical decisions, or change a deployed definition's ontology pin. See [Phase 6.9 in the roadmap](../ROADMAP.md#bpmn-designer-and-workflow-integration) for remaining dependency and checkpoint coverage.

