# Authenticated BPMN editor gateway

Run the same-origin editor and its restricted command adapter from the repository root with Node 20 or later:

```sh
RAFTDB_HTTPS_ORIGIN=https://db.example.test:8443 \
RAFTDB_HTTPS_CA=cluster-ca.pem \
RAFTDB_WORKFLOW_MODEL=build/workflow/workflow_model \
node interfaces/workflow-editor/server.mjs
```

The service listens on `127.0.0.1:8082` by default. Configure `RAFTDB_WORKFLOW_EDITOR_PORT` and, when a reverse proxy supplies the public HTTPS origin, set `RAFTDB_WORKFLOW_EDITOR_ORIGIN` to that exact origin. The service serves only the editor's static assets and same-origin `/v1/execute` and `/v1/workflow/publish` endpoints. It never accepts a caller-selected RaftDB origin, path, command executable or filesystem destination.

The browser sends a bearer token in the request header for each catalog read, operation-catalog read, definition read or publication. The editor clears the password field before sending the request and does not store credentials. The service forwards that caller credential to the fixed HTTPS RaftDB origin. Publication first verifies access to the selected ontology, compiles the bounded BPMN folder with the configured `workflow_model` executable, then stages the immutable package with idempotent `workflowDraft`, `workflowPart` and `workflowDeploy` commands and reads back the published version. RaftDB remains responsible for authorization and canonical validation.

The browser enters tenant, catalog and exact ontology version. The authenticated gateway now forwards the `workflowOperations` read for the selected scope; the result includes a revision fence and only rows visible under the caller's current `WorkflowOperation` policy. The editor's compatibility message checks existing pinned task rule/property references against the selected published version. It reports missing or type/class-changed references; it does not inspect deployed or running workflow instances.
