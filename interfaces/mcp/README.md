# RaftDB MCP memory tools

This MCP server uses standard input and output and connects to the HTTPS RaftDB gateway with one caller credential per process. Install dependencies with `npm ci`. Configure your MCP client to launch `node` with the absolute path to `server.mjs` as its argument. Provide `RAFTDB_HTTPS_ORIGIN`, `RAFTDB_ACCESS_TOKEN`, and `RAFTDB_HTTPS_CA` when the gateway uses a private certificate authority. Use a short-lived access token issued for the caller's RaftDB identity.

| Tool | Result |
|---|---|
| `read_workflow_state` | Read one authorized case with the visible process/version, active step, case revision, checkpoint and freshness, plus signal and proposal actions permitted to this caller at the same Raft fence. Historical reads remain inspectable and return no actions. Decision evidence is exposed by the dedicated explanation tools. |
| `read_task` | Read the visible active task, checkpoint freshness, direct signal actions and governed `proposalActions` available to the caller. Historical reads never offer actions. |
| `read_workflow_action` | Read an authorized action proposal and its review or execution revision, optionally at a historical recording revision. |
| `propose_workflow_action` | Propose one named signal for a delegate using the exact task revision and token. |
| `review_workflow_action` | Approve or reject a proposal as a separate reviewer. |
| `execute_workflow_action` | Execute an approved signal as its delegate after current authorization and task-state checks. The case transition and receipt are atomic. |
| `explain_decision` | Reproduce one exact-match workflow decision from its recorded inputs and immutable pinned decision table, with current case, history, definition and ontology authorization. |
| `preview_decision` | Preview a pinned exact-match decision using one ontology-property value at a selected recording revision and recorded valid time. Requires current case, history, workflow-definition, ontology-operation and source-property permissions; returns matched/no-match with source coordinates and performs no workflow transition. |
| `read_fact` | Read one entity key under a published ontology and adopted schema. Fields use stable property IDs. |
| `read_history` | Read the visible portions of a half-open validity interval at one recording revision. |
| `traverse` | Follow a named relationship in either direction and return authorized assertion sources and recording revisions. |
| `recall` | Read a note or decision record and follow an outgoing relationship to its evidence at the same effective and recording point. |
| `explain_inference` | Read derived relationships with each independently visible proof and its published rule. |
| `preview_ontology_impact` | Compare a staged draft to the publication active at a pinned point. |
| `append_note` and `read_note` | Commit or retrieve a note, with a source reference and authenticated recording identity. |
| `read_note_history` | Read the visible portions of a saved note's validity timeline at one recording revision. |
| `propose_note_correction` and `read_note_proposal` | Propose a correction against the note's recording revision and read its review status. |
| `review_note_correction` | Approve or reject a pending correction under the caller's review policy. |

Ontology-memory requests use tenant, catalog and exact version. Workflow-state reads use tenant and instance, with optional valid-time and recording-revision coordinates. Model a decision note as a class and its evidence as a named relationship. The `recall` tool takes the note's stable class ID, key and evidence predicate. One Raft authorization fence covers the adopted schema, decision row and evidence assertions. The schema must have been adopted by the selected recording revision. The gateway applies current catalog, assertion, endpoint, row and field permissions to that point. Requests pinned to an earlier time or revision require history access. Recall also requires history access for its evidence at the pinned point.

Workflow-state reads delegate to `workflowState`. The gateway enforces the caller's current tenant and `WorkflowCase` permissions. Supplying `at` or `revision` makes the read historical and requires current history permission. The MCP wrapper returns the gateway's state and `asOfRevision` without deriving permitted actions or replaying decisions.

`read_task` delegates to the single-fence `workflowTask` gateway operation. For the event-graph workflow profile, the gateway returns outgoing signal names only when the caller can currently write the case and read its pinned definition. Historical and stale observations are descriptive and include no actions. The command endpoint rechecks permissions and expected case revision when a caller later signals the workflow; the task read is not an authorization token. BPMN token activities and ontology-bound task execution have separate capability profiles.

`explain_decision` takes `tenant`, `instance`, `caseRevision` and an optional recording `revision`. It locates the committed case event under one current-policy Raft fence, requires current read and history access to the case, its pinned workflow definition, and the pinned ontology catalog, then re-runs only the registered `decision-table-exact-match-v1` matcher over the recorded caller inputs. Any missing, masked, unauthorized or mismatched evidence returns one unavailable result. The read does not execute workflow activities or call external systems. This bounded explanation does not provide a counterfactual preview: current decision inputs come from the caller, so a knowledge revision cannot change them. A preview requires a future immutable evaluator that reads version-pinned ontology or business evidence.

The tools return structured content along with a text representation for clients that use text responses. Source references are returned as data from RaftDB. Date, decimal, wide integer and other exact values retain the engine's tagged scalar representation. [RaftDB typed values](../../TYPED-VALUES.md) · [MCP tools](https://modelcontextprotocol.io/specification/2026-07-28/server/tools)

With the GraphQL and MCP dependencies installed, run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-graphql --mcp` from the repository root. The test starts three voting Raft processes and verifies the MCP tool protocol, recorded evidence, field masking and revoked catalog access over the actual HTTPS gateway.

Writes require a caller-supplied idempotency key. A committed append returns its original receipt on retry. A correction starts in `pending`. Approval requires write permission on both `OntologyMemoryReview` and the existing and proposed `OntologyMemoryNote` values. Proposal access is governed by `OntologyMemoryProposal`. A successful rejection records that decision in the proposal history. Approval changes the note only if its expected recording revision still covers the specified interval. An unavailable quorum returns `unconfirmed`, and the caller can retry the identical operation with the same key.

`append_note` and `propose_note_correction` accept an optional `evidence` object with an assertion ID in `assertion`, a committed `revision` and an effective instant in `at`. The assertion must be active in the note's catalog version at that point. Saving a linked note, proposing a correction with evidence and approving it require authorization to read the cited assertion and its endpoints at the pin. Approval also requires access to the proposal's `evidence` field. A correction inherits the previous citation when `evidence` is omitted. Pass `null` to remove it on approval.

`read_note` and `read_note_proposal` resolve a permitted citation within the same Raft authorization fence as the note or proposal. They return its `at` and `revision` with the visible assertion fields. Losing access to the catalog, assertion or endpoint hides the entire citation. Field policies can hide individual citation fields such as the assertion's source or recording revision. The note's own recording identity and `source` retain their existing policy.

`read_note_history` takes the note's catalog scope and ID, a starting instant `from`, and an optional exclusive `to`. Omit `to` or pass `null` for an open interval. Each row gives the clipped `validFrom` and `validTo`, with the note's permitted fields and citation at that slice. The returned `revision` identifies the observed recording snapshot. To continue, pass `nextFrom` as `from` and reuse that `revision` and the original `to`. The default limit is 64 visible rows and the maximum is 128. A `null` continuation means there are no more visible rows. Each call checks current read and history permissions for the note and its citations.

Run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-memory --mcp` to verify writes and review controls through a real MCP client and Raft gateway.


Governed workflow actions currently support named signals only. Proposals require `WorkflowActionProposal` write permission; reviewers need `WorkflowActionApproval` write permission and cannot be the proposer or delegate; delegates need `WorkflowActionCase` and `WorkflowActionExecution` write permissions. The server rechecks current grants and the exact task revision/token at execution. Status reads require current case and proposal access, with history permission for pinned revisions. A rejected or stale execution preserves the case state; successful execution and its receipt share one Raft commit.
