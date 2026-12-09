# RaftDB workflow engine — parallel track W

This module is independent of database migration track M. It uses portable C++17 with no third-party dependencies. The database never depends on the workflow engine.

| Milestone | Scope | Status |
|---|---|---|
| W1 | Deterministic version-pinned state machine, start/signal, optimistic revision, command deduplication, independent tests | Verified: native CI run 48232327193 |
| W2 | Native temporal store adapter, replicated atomic transitions, historical valid/transaction-time queries | Local adapter verified in CI run 48232956242; W2b native replicated adapter verified in CI run 48233437506 |
| W3 | Durable timers, activities, retries, transactional outbox, fencing and recovery | Planned |
| W4 | Parallel tokens, joins, compensation and subflows | Planned |
| W5 | BPMN/DMN import and validation, human tasks, authorization and AI activities | Planned |
| W6 | Browser WASM and WASI host integration, process mining, simulation and benchmarks | Planned |

## Build

    cmake -S workflow -B /tmp/raftdb-workflow
    cmake --build /tmp/raftdb-workflow
    ctest --test-dir /tmp/raftdb-workflow --output-on-failure

The kernel accepts explicit external events, never calls a clock or external system, and produces ordered revision records. Definition IDs and versions must be immutable in the future definition catalog. The current test store is single-threaded and in memory; reconstructing an Engine from that store is not a disk-crash recovery test.

## Database integration contract

Use the authoritative replicated state machine, not direct writes to a follower's SQLite file. A single quorum-committed command must validate expected revision, enforce per-instance command uniqueness, persist transition history and current projection, and (when implemented) commit business mutations and outbox entries atomically. The database assigns transaction time; business valid time must be explicit and separate. Authorization must be evaluated using current policy before executing or inspecting a workflow. Never replay external effects when reconstructing historical state.

Store::load is a consistent instance history snapshot; Store::commit must enforce the optimistic revision and deduplication in its transaction. The first implementation reads full history for clarity; indexed projection and command lookup are future optimizations. Production persistence, distributed execution, version catalog, actor authorization, activity side effects, and temporal timestamps are not implemented yet.

Preserve the existing database CI and browser regression pipeline. Native, browser WASM and WASI builds should share source; target-specific adapters belong outside this kernel. W1 does not claim WASM or Wasmer verification.

## W2a — standalone temporal database integration

LocalTemporalStore opens only an already initialized standalone native RaftDB format (application_id 1380205108, version 1). It rejects the clustered format and uses the existing temporal_transactions, temporal_versions and local_receipts tables. Each successful transition writes an append-only event in relation workflow_events, entity key instance:revision, valid interval [effective_at,infinity), and transaction interval [local_db_revision,infinity). The state at a historical point is the last event visible in both time dimensions. Equal effective times are ordered by workflow revision. Retroactive workflow transitions are rejected; historical simulation and correction semantics remain future work.

BEGIN IMMEDIATE serializes local writers; optimistic revision and command uniqueness are checked again before insertion. The receipt, transaction metadata and event commit together. Negative local request IDs are reserved by this adapter (the existing operator CLI accepts positive request IDs). Explicit proposed recorded time is clamped with the database's HLC convention. No operating-system clock is consulted. Existing native CLI queries can read individual workflow facts and ordinary native mutations share the same transaction sequence.

This is a trusted local integration, not the replicated state machine. Direct SQL is used only for append-only local events and is not authorized by the secured gateway. Do not write to workflow_events through the generic operator interface; the namespace is a convention, not a security boundary. The event journal is the source of the current projection, with full-history reads (no separate indexed projection yet). The adapter assumes exclusive use of its connection by one caller; separate connections are serialized by SQLite. There is no outbox, distributed locking, arbitrary business mutation atomicity, actor authorization, encrypted storage or Wasmer/browser runtime integration. Do not run this adapter on a replica. W2b must introduce an authoritative Raft command and preserve events and receipts across snapshots; no follower-side SQL writes.

The CTest integration initializes the database using the actual native RaftDB CLI, tests both time dimensions, duplicate and stale revisions, reopen, effective-time regression rejection, rollback on injected SQL failure and native CLI interoperability. Native integration is enabled by default; use -DWORKFLOW_LOCAL_SQLITE=OFF for a dependency-free kernel-only build. W2a native build and CTest passed in CI run 48232956242.

## W2b — native replicated workflow commands

The native Raft host accepts a compact JSON command (maximum 511 bytes) with op workflow, explicit proposed timestamp ts, effective valid time at, instance, expected workflow revision and event. Starting uses event="" and expected=0 with a definition object {id,version,initial,steps}; steps maps step names to event-to-target objects, with empty objects representing terminal steps. Signals supply a nonempty event, expected>0 and no definition. Request ID is the existing positive Raft request ID and is the workflow command identity.

The same portable C++ interpreter runs only on committed commands. SQLite transaction metadata uses the committed Raft index and existing HLC convention; event and receipt are atomic. Failed semantic commands (stale revision, missing instance, invalid event, terminal state or backward valid time) produce durable rejection receipts without inserting an event. A definition is pinned in the first event; subsequent starts using the same definition ID/version must use an identical graph. Generic native cluster temporal mutation commands cannot write the workflow_events relation (case insensitive). Historical point reads use the existing temporal query command. Existing snapshot application tables carry the graph, event and receipt histories; snapshot validation recognizes workflow rejection outcomes. Mixed old/new binaries are unsupported.

This branch incorporates the native mTLS host and peer transport from main at 2f8b078; main itself has not been changed. The native cluster remains a trusted loopback operator interface with no client authorization or quorum-fenced reads. The workflow path currently uses full-history scans and direct SQLite statements inside the committed application callback, not the general native transaction sequencer. No atomic business-data mutation, outbox, timers, parallel tokens, production security or browser/WASI integration is claimed. The small command envelope limits definition size; a separate replicated definition registry is future work.

Independent CTest builds the actual native Raft cluster and runs the existing three-process temporal regression scenario extended with workflow version, stale/invalid/terminal outcomes, historical reads, duplicate requests, reserved relation, failover, minority isolation, automatic snapshot catch-up and restart assertions on both UDP and mTLS. Native build and all four CTest suites passed in CI run 48233437506 (kernel, local temporal, UDP Raft, mTLS Raft). Full main-branch integration and browser/WASI verification remain outstanding.
