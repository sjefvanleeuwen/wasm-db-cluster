# RaftDB MCP memory tools

This MCP server uses standard input and output and connects to the HTTPS RaftDB gateway with one caller credential per process. Install dependencies with `npm ci`. Configure your MCP client to launch `node` with the absolute path to `server.mjs` as its argument. Provide `RAFTDB_HTTPS_ORIGIN`, `RAFTDB_ACCESS_TOKEN`, and `RAFTDB_HTTPS_CA` when the gateway uses a private certificate authority. Use a short-lived access token issued for the caller's RaftDB identity.

| Tool | Result |
|---|---|
| `read_fact` | Read one entity key under a published ontology and adopted schema. Fields use stable property IDs. |
| `read_history` | Read the visible portions of a half-open validity interval at one recording revision. |
| `traverse` | Follow a named relationship in either direction and return authorized assertion sources and recording revisions. |
| `recall` | Read a note or decision record and follow an outgoing relationship to its evidence at the same effective and recording point. |
| `explain_inference` | Read derived relationships with each independently visible proof and its published rule. |
| `preview_ontology_impact` | Compare a staged draft to the publication active at a pinned point. |
| `append_note` and `read_note` | Commit or retrieve a note, with a source reference and authenticated recording identity. |
| `propose_note_correction` and `read_note_proposal` | Propose a correction against the note's recording revision and read its review status. |
| `review_note_correction` | Approve or reject a pending correction under the caller's review policy. |

Use the tenant, catalog and exact version in every request. Model a decision note as a class and its evidence as a named relationship. The `recall` tool takes the note's stable class ID, key and evidence predicate. One Raft authorization fence covers the adopted schema, decision row and evidence assertions. The schema must have been adopted by the selected recording revision. The gateway applies current catalog, assertion, endpoint, row and field permissions to that point. Requests pinned to an earlier time or revision require history access. Recall also requires history access for its evidence at the pinned point.

The tools return structured content along with a text representation for clients that use text responses. Source references are returned as data from RaftDB. Date, decimal, wide integer and other exact values retain the engine's tagged scalar representation. [RaftDB typed values](../../TYPED-VALUES.md) · [MCP tools](https://modelcontextprotocol.io/specification/2026-07-28/server/tools)

With the GraphQL and MCP dependencies installed, run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-graphql --mcp` from the repository root. The test starts three voting Raft processes and verifies the MCP tool protocol, recorded evidence, field masking and revoked catalog access over the actual HTTPS gateway.

Writes require a caller-supplied idempotency key. A committed append returns its original receipt on retry. A correction starts in `pending`. Approval requires write permission on both `OntologyMemoryReview` and the existing and proposed `OntologyMemoryNote` values. Proposal access is governed by `OntologyMemoryProposal`. A successful rejection records that decision in the proposal history. Approval changes the note only if its expected recording revision still covers the specified interval. An unavailable quorum returns `unconfirmed`, and the caller can retry the identical operation with the same key.

Run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-memory --mcp` to verify writes and review controls through a real MCP client and Raft gateway.
