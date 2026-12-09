# RaftDB workflow engine — parallel track W

This module is independent of database migration track M. It uses portable C++17 with no third-party dependencies. The database never depends on the workflow engine.

| Milestone | Scope | Status |
|---|---|---|
| W1 | Deterministic version-pinned state machine, start/signal, optimistic revision, command deduplication, independent tests | Verified: native CI run 48232327193 |
| W2 | Native temporal store adapter, replicated atomic transitions, historical valid/transaction-time queries | Local adapter verified in CI run 48232956242; W2b native replicated adapter verified in CI run 48233437506 |
| W3 | Durable timers, activities, retries, transactional outbox, fencing and recovery | W3a verified including causality refinement (48233896045); W3b activity queue verified in CI 48234320193; worker/outbox remain |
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

## W3a — durable revision-bound timers

A successful workflow start or signal can optionally include a timer object {id,event,due}. The event must be an outgoing edge of the newly reached step, the timer ID must not have been used in that instance, and due must be no earlier than the transition's effective valid time. A savepoint rolls back the workflow event if timer creation is invalid; the rejection receipt still commits. Creation and transition are atomic. Timers use append-only bitemporal workflow_timers records keyed instance:id:1 (pending) and instance:id:2 (fired or stale). The generic cluster temporal write interface reserves the relation case-insensitively.

The local diagnostic command due-timers NOW LIMIT (1..100) lists pending due timers in deterministic due/key order. An external trusted scheduler submits a normal workflow signal carrying fire:timer-id, the original expected workflow revision and configured event. Both explicit proposed time and effective valid time must be at least due. The committed transition and fired marker share a transaction; repeated, early, incorrect or superseded fires cannot perform another transition. A due timer whose original workflow revision was superseded records a stale marker on a correctly formed fire attempt. The caller must provide trustworthy times and unique positive Raft request IDs. No OS wall clock is read on replicas.

Snapshots and retained-log recovery preserve pending and final timer records. The UDP and mTLS integration suites exercise atomic rejection, historical queries, early/wrong event rejection, stale revisions, duplicate fire attempts, failover, pending timers through compaction and whole-cluster restart. All four native CTest suites passed in CI 48233788878. A subsequent refinement prevents retiring a stale timer at a valid time earlier than the superseding workflow transition; its regression test passed in CI 48233896045.

This is a durable timer protocol, not yet an automatic production timer service. Discovery is a local diagnostic query, not quorum-fenced. A stale read may propose unnecessary commands but the committed application validates them. The external scheduler, activity leasing, retries/backoff, timeout policies, transactional outbox and worker fencing remain W3b/W3c. No external effects execute inside the Raft callback. Browser/WASI and production authentication remain outstanding.

## W3b — durable activity queue

A workflow start or signal can optionally include activity {id,kind,success,failure,attempts,backoff}; success and failure must be outgoing events of the newly reached state. Creation is atomic with the workflow transition; invalid specifications roll back the transition. The queue is an append-only temporal journal in workflow_activities, with a record key instance:id:Raft-index. It is protected from generic cluster writes. Discovery via ready-activities NOW LIMIT is local diagnostic only.

The trusted operator submits op activity with instance, id, worker, action and now. claim adds duration (1..86400000 ms); a committed claim's receipt revision is its fencing token. complete/fail/expire supply fence. Claims are serialized by Raft; expired leases may be reclaimed while attempts remain. Failure/expiry with remaining attempts returns the task to ready with fixed retry backoff. Exhaustion emits the failure event; completion emits the success event. Workflow transition, activity record and receipt are atomic. Wrong worker, old fence, premature expiry, stale revision and late completion cannot advance the workflow. The expiry command uses the recorded worker identity; it is a trusted scheduler operation, not a worker-authentication mechanism. All supplied times are explicit and must come from a trusted host. The state machine performs no external side effects.

Workers must wait for an applied claim receipt, use the stable instance/activity ID as an external idempotency key and pass the fence to downstream systems that support it. External side effects are at-least-once, not exactly-once. A worker dispatcher, trusted time source, automatic lease renewals/expiry polling, result payloads, authenticated worker identity, generalized outbox, and atomic business mutations are not implemented. Full-history scans remain unoptimized. Native UDP/mTLS tests cover atomic creation, lease conflicts, expiry, retry delay, exhaustion, failover and snapshot recovery; all four native CTest suites passed in CI 48234320193. No browser/WASI claims.
