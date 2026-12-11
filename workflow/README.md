# RaftDB workflow engine — parallel track W

This module is independent of database migration track M. The portable execution kernel uses C++17 with no third-party dependencies. Native adapters use SQLite/OpenSSL, and the optional XML importer uses libxml2. The database storage layer does not depend on workflow semantics; the native Raft host integrates both.

| Milestone | Scope | Status |
|---|---|---|
| W1 | Deterministic version-pinned state machine, start/signal, optimistic revision, command deduplication, independent tests | Verified: native CI run 48232327193 |
| W2 | Native temporal store adapter, replicated atomic transitions, historical valid/transaction-time queries | Local adapter verified in CI run 48232956242; W2b native replicated adapter verified in CI run 48233437506 |
| W3 | Durable timers, activities, retries, transactional outbox, fencing and recovery | W3a/W3b verified; W3c leader scheduler verified in native CI 48235042276; worker adapter verified by native CI 48235422978; generalized business outbox outstanding |
| W4 | Parallel tokens, joins, compensation and subflows | Bounded product graph and explicit subflow/compensation paths implemented; native tests passed 48235042276; independent durable child/activity tokens and automatic saga orchestration outstanding |
| W5 | BPMN/DMN import and validation, human tasks, authorization and AI activities | Strict XML subset, decision tables and task-policy/worker interfaces implemented; native tests passed 48235042276; authenticated task enforcement and broader standard support outstanding |
| W6 | Browser WASM and WASI/Wasmer host integration | Portable kernel passed Wasmer CI 48235215911; native, browser and Wasmer all verified in CI 48235422978; full distributed DB adapters outstanding |
| W7 | Temporal process mining, historical simulation, benchmarks | Native metrics and historical simulation verified 48235215911; benchmark passed native CI 48235422978 |
| W8 | Complete OMG BPMN 2.0.2 conformance across modeling, execution, BPEL execution and choreography | W8.1 adds versioned drafts. W8.2 adds a standalone diagram editor and first Chromium interchange evidence. All four conformance classes are open. [Implementation steps and acceptance checks](BPMN-CONFORMANCE.md) |

## Build

    cmake -S workflow -B /tmp/raftdb-workflow
    cmake --build /tmp/raftdb-workflow
    ctest --test-dir /tmp/raftdb-workflow --output-on-failure

The kernel accepts explicit external events, never calls a clock or external system, and produces ordered revision records. Published definition versions are immutable. The current test store is single-threaded and in memory; reconstructing an Engine from that store is not a disk-crash recovery test.

## Authenticated database adapter

The database gateway accepts the following JSON commands at `POST /v1/execute`. Send a bearer token. A committed workflow definition has a tenant, an ID and an immutable version. A case pins all three when it starts.

| Operation | Fields and result |
|---|---|
| `workflowPublish` | Send `tenant`, `ik` and a compact graph with `id`, `version`, `initial` and `steps`. An event maps to the name of its next step. An empty step is terminal. Publishing different contents for the same version returns a conflict. |
| `workflowStart` | Send `tenant`, `instance`, `definition`, `version`, `at` and `ik`. The start creates instance revision 1. |
| `workflowSignal` | Use the same coordinates and add `event` and `expected`, the current instance revision. A stale revision yields a committed rejection. A successful signal records the authenticated writer and the new instance revision. |
| `workflowState` | Send `tenant` and `instance`. Optional `at` selects effective time in Unix milliseconds. Optional `revision` selects the database revision at which the state was known. The response includes the visible state, selected data revision, and the committed Raft journal checkpoint used for the read. It labels the observation `current` or `historical` and reports complete coverage for this authorized single-instance lookup. |
| `workflowTask` | Send the same case coordinates as `workflowState`. Returns the visible state, observed/fence revisions, freshness and outgoing signal names. Actions are offered only for current observations when the caller can read the pinned definition and write that exact case; historical reads return no actions. |

`workflowState` reads state, the journal checkpoint and policy context under one committed fence. `asOfRevision` remains the selected data revision for compatibility. `checkpoint.revision` identifies the engine fence that served the request; `freshness.status` is `current` only when no historical valid-time or revision coordinate was requested, otherwise it is `historical`. `coverage.complete` means the authorized single-case lookup was fully evaluated; it does not imply a scan of all cases or dependency paths.

`workflowTask` is an advisory read: the listed signal names are valid outgoing edges of the visible event-graph state, not an execution token. It applies the caller's current case-write and definition-read policies at the same Raft fence. A later `workflowSignal` must still provide the expected instance revision and will recheck authorization and state.

For example, publish `{"id":"OrderApproval","version":"v1","initial":"review","steps":{"review":{"approve":"done"},"done":{}}}`. Start an instance with `definition: "OrderApproval"` and `version: "v1"`. Its first approval sends `event: "approve"` and `expected: 1`. The receipt's `revision` is a database coordinate. The case's `instanceRevision` counts its transitions.

Grant publication through `WorkflowDefinition` write policy and case commands through `WorkflowCase` write policy. A state lookup requires a current read grant. A pinned time or revision also requires history access for each returned field. The gateway applies each caller's current identity and tenant when reading a case or retrying a command. An authorized retry with the same actor, exact command and `ik` retrieves its original receipt across leader changes.

For example, publish `{"id":"OrderApproval","version":"v1","initial":"review","steps":{"review":{"approve":"done"},"done":{}}}`. Start an instance with `definition: "OrderApproval"` and `version: "v1"`. Its first approval sends `event: "approve"` and `expected: 1`. The receipt's `revision` is a database coordinate. The case's `instanceRevision` counts its transitions.

Grant publication through `WorkflowDefinition` write policy and case commands through `WorkflowCase` write policy. A state lookup requires a current read grant. A pinned time or revision also requires history access for each returned field. The gateway applies each caller's current identity and tenant when reading a case or retrying a command. An authorized retry with the same actor, exact command and `ik` retrieves its original receipt across leader changes.

### Publish a BPMN package

Run `workflow_model --package approval.bpmn v1` to build a deployment package using the native BPMN document validator. The package contains the supported executable graph and the exact original documents, including their diagrams and local BPMN imports, encoded as Base64. The supported graph uses the W8.1 linear event profile. A DMN execution profile is recorded separately as unavailable. Authoring and exchange use their own acceptance tests.

A task may bind the registered built-in `decision-table-exact-match-v1` operation. Its `operation` object contains `hitPolicy` (`unique` or `first`), an output name in the task's string `outputs`, and ordered `{when, result}` rows. These rows are owned by the immutable workflow definition; they are not read from or evaluated as ontology rules. Conditions name string task inputs supplied by the caller; RaftDB does not read business records for them. Results name outgoing event IDs for that graph step. Invoke it with `workflowDecision`, sending the active instance's expected revision, valid time and exact input map. RaftDB evaluates the table and applies the selected workflow transition in one committed command. The receipt and case state retain source provenance for the workflow definition, caller inputs, ontology type pin, outputs and selected event; retrying the same command returns the same decision. Invocation requires workflow-case write authorization and access to the pinned ontology catalog. A separate task `rule` field continues to reference an ontology rule but this operation does not execute that rule.

This operation is a deliberately small registered runtime subset. It uses exact string equality and unique/first hit policies; it does not parse arbitrary DMN documents, implement FEEL, execute user code, or evaluate ontology inference rules. The ontology-property registry supports the bounded exact-match input profile; general rule execution remains open Phase 6.6 work.

A separate versioned `WorkflowOperation` registry can bind one exact-match input to a published, adopted ontology string property. Register an immutable property operation with `workflowOperationRegister`, naming its tenant, operation ID and version, catalog/version, and stable property ID. A workflow input mapping may add `sourceOperation: {operation, version}`; deployment resolves it and pins the registry revision, ontology publication and adopted schema revisions, and evaluator ID in the immutable workflow definition. Existing caller-string inputs stay supported.

For a property-sourced input, `workflowDecision.values` carries `{inputName: {entity: entityKey}}`. The committed decision reads exactly one authorized property row at the command's valid time and prior recording revision. It records the resolved value, actor and operation/evaluator/ontology pins, plus the source relation, entity key, field, source recording revision, selected revision and valid interval. Missing, multiply matched, masked, or type-mismatched values reject the decision before the workflow transition. The first property profile accepts string properties because the exact-match table compares strings. It does not yet support relationship assertions or inferred proofs. The current `workflowDecisionExplain` profile only reproduces caller-input decisions; property-backed decisions retain their source evidence but remain unavailable to that recorded-decision explanation.

The read-only `workflowDecisionExplain` operation takes a tenant, instance, case revision and optional recording revision. It resolves the exact committed case event under one current-policy fence, requires case and definition history access plus current access to the pinned ontology catalog, and re-runs only the registered exact-match table against the caller values already recorded in that event. A missing, masked, unauthorized or mismatched pin is returned as unavailable. It never advances the workflow or invokes activities. This verifies the table match and recorded provenance; it does not explain arbitrary DMN/FEEL or ontology inference decisions.

A read-only `workflowDecisionPreview` (MCP tool `preview_decision`) supports the bounded property-backed input profile. It fixes the recorded case event, valid time, workflow definition and operation, verifies the original source evidence, then reads the same entity property at a requested recording revision and evaluates the immutable exact-match table. Results are labeled counterfactual and include the selected revision and property provenance. The preview requires current case/history, definition, ontology-operation and source-property permissions under one gateway authorization fence. It returns unavailable when source evidence is missing or masked and never writes, advances a workflow, or invokes activities. Caller-input-only previews, candidate-rule changes, FEEL and inferred proofs are not supported.

A linear BPMN package may include a `bindings` object with an ontology `catalog` and `version`, plus task entries containing the graph `element`, ontology `rule`, and typed `inputs` and `outputs`. Each mapping names a stable ontology `property` and its catalog `type`. At deploy, RaftDB resolves the pin in the package tenant, checks the task, rule, property and type references against the published ontology, and records the ontology publication revision and resolved property classes in the immutable workflow definition. The publisher must also have read access to that ontology version. A later catalog publication does not change an existing workflow definition. Authorized callers receive a deploy `diagnostic` such as `ontology-version-missing`, `task-reference-unresolved`, `rule-reference-unresolved`, `property-reference-unresolved` or `property-type-mismatch`; callers without access to the pinned catalog receive only the generic authorization denial. Token-execution BPMN packages do not yet accept these bindings; broader rule execution remains Phase 6.6 work.

Upload the JSON bytes in parts of up to 96 bytes. The entire package can use up to 2,048 parts. Each write requires `ik`.

| Operation | Fields and result |
|---|---|
| `workflowDraft` | Send `tenant`, `draft`, `definition`, `version` and `parts` to stage a named package. |
| `workflowPart` | Send `tenant`, `draft`, `index` and lowercase `hex`. Parts can arrive in any order. An identical part is safe to retry. |
| `workflowDeploy` | Send `tenant` and `draft`. The owner's authorized command checks the assembled manifest, graph and source file envelope, then atomically publishes the version. An exact repeat returns its `publicationRevision`. A conflicting version is rejected. |
| `workflowDefinition` | Send `tenant`, `definition` and `version`. Optional `revision` selects a published version at an earlier recording revision and applies history access. Current `WorkflowDefinition` read policy governs the returned graph, bundle, profile and provenance fields. |

The native BPMN compiler checks executable document semantics before producing the graph. The replicated commit validates the uploaded graph and source manifest, preserving the compiler's input archive as supplied by the authorized publisher. Partial packages cannot start cases or appear as published definitions.

### Existing application and operator journals

The authenticated adapter keeps its case history private to the tenant. The trusted operator workflow uses separate internal relations under `@operator/`. Applications can create or continue writing ordinary tables named `workflow_events`, `workflow_timers` and `workflow_activities`. On opening an older database or installing a snapshot, RaftDB identifies each earlier operator record by its originating transaction and receipt. Its entity key, original revision and value are preserved.

An operator can read an internal event explicitly with `get @operator/workflow_events order:1 REVISION VALID_TIME`. The older short name `get workflow_events …` resolves the application table when that table contains records. Otherwise it resolves the operator journal. Authorized application queries always use the application table.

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

### Governed workflow signal actions

A governed action is a proposal to emit one named signal from the exact active task. Read `workflowTask` or MCP `read_task` first; current authorized delegates receive `proposalActions` with signal names and a `stepToken` equal to the observed `instanceRevision`. Historical task reads never advertise proposal actions.

| Operation | Fields and result |
|---|---|
| `workflowActionPropose` | `tenant`, `instance`, `delegate`, exact `expected` revision and `stepToken`, `action: {kind: "signal", event}`, and `ik`. Creates a pending proposal keyed by the idempotency key. |
| `workflowActionReview` | `tenant`, `proposal`, `expected` proposal revision, `decision` (`approve` or `reject`) and `ik`. The reviewer must differ from both proposer and delegate. |
| `workflowActionExecute` | `tenant`, `proposal`, `expected` approval revision and `ik`. The named delegate presents their own credential. |
| `workflowActionGet` | `tenant`, `proposal`, and optional recording `revision`. Returns the authorized proposal status. |

Grant `WorkflowActionProposal` write to proposers, `WorkflowActionApproval` write to reviewers, and `WorkflowActionCase` plus `WorkflowActionExecution` write to delegates. Case reads, workflow-definition reads, proposal reads and historical reads remain separately authorized. At proposal, review and execution, RaftDB verifies the tenant, pinned workflow definition, current case revision, exact task token, outgoing signal and current grants. Execution rechecks the reviewer's approval grant. Revoked or stale actions are recorded as rejected without changing the case. A successful signal transition and its committed proposal receipt are written in one Raft command; retrying the same key returns the original receipt. This profile supports named signals only; it does not execute arbitrary commands, typed task advances, activities or external calls.
## W3b — durable activity queue

A workflow start or signal can optionally include activity {id,kind,success,failure,attempts,backoff}; success and failure must be outgoing events of the newly reached state. Creation is atomic with the workflow transition; invalid specifications roll back the transition. The queue is an append-only temporal journal in workflow_activities, with a record key instance:id:Raft-index. It is protected from generic cluster writes. Discovery via ready-activities NOW LIMIT is local diagnostic only.

The trusted operator submits op activity with instance, id, worker, action and now. claim adds duration (1..86400000 ms); a committed claim's receipt revision is its fencing token. complete/fail/expire supply fence. Claims are serialized by Raft; expired leases may be reclaimed while attempts remain. Failure/expiry with remaining attempts returns the task to ready with fixed retry backoff. Exhaustion emits the failure event; completion emits the success event. Workflow transition, activity record and receipt are atomic. Wrong worker, old fence, premature expiry, stale revision and late completion cannot advance the workflow. The expiry command uses the recorded worker identity; it is a trusted scheduler operation, not a worker-authentication mechanism. All supplied times are explicit and must come from a trusted host. The state machine performs no external side effects.

Workers must wait for an applied claim receipt, use the stable instance/activity ID as an external idempotency key and pass the fence to downstream systems that support it. External side effects are at-least-once, not exactly-once. A worker dispatcher, trusted time source, automatic lease renewals/expiry polling, result payloads, authenticated worker identity, generalized outbox, and atomic business mutations are not implemented. Full-history scans remain unoptimized. Native UDP/mTLS tests cover atomic creation, lease conflicts, expiry, retry delay, exhaustion, failover and snapshot recovery; all four native CTest suites passed in CI 48234320193. No browser/WASI claims.

## W3c — scheduler and worker bridge

The trusted native host exposes `scheduler-tick NOW`, `scheduler-on` and `scheduler-off`. When enabled, its leader loop checks for due timers and expired leases every 250 ms after applying all outstanding proposals. The scheduler records the time in the proposed command. Replicas replay that value. Scheduler request IDs start at 2,000,000,007 and advance in steps of eight using durable receipts. The seven client gateway node IDs use the other seven residues. A native operator can enable scheduling on each eligible node after startup. The WASI pipe accepts explicit ticks with a trusted host timestamp. Production clock validation and authenticated worker identities remain open.

The activity journal is a specialized transactional work outbox: scheduling is atomic with workflow transition, claims and completion are quorum committed, and the C++ WorkerTransport/OperatorTransport adapter accepts a host-provided committed-submission callback and clock. The callback must allocate unique request IDs, wait for the receipt, and distinguish ambiguous outcomes. No external API or AI handler runs on a Raft replica; callers supply handlers and stable idempotency keys. A general outbox for arbitrary business mutations, durable worker service, payload/result data and heartbeat renewal remain outstanding.

## W4 — bounded composition

composition.hpp compiles reachable product states for independent branches (default maximum 24 states), names branch events b0_EVENT etc., and uses an AND join when every branch is terminal. It reuses the ordinary durable Engine and the existing Raft workflow command protocol. It does not launch multiple activities concurrently for one instance: current activity/timer bindings are single-workflow-revision based. The inline-subflow compiler namespaces child states and links a terminal parent call site via enter; child instances are not separately persisted. The compensation compiler creates explicit reverse-order undo paths; automatic compensation stack persistence, child-instance orchestration and arbitrary fork/join BPMN graphs are future work. The native integration test executes a two-branch product graph through Raft and verifies the join and temporal metrics.

## W5 — process modeling and task governance

workflow_model BPMN_FILE VERSION imports a bounded BPMN 2.0 XML subset (one process, start/end events, basic/user/service tasks, exclusive gateway, sequence flow IDs interpreted as explicit events). It emits the compact graph JSON for existing start commands. It rejects unsupported node semantics and DTDs, disables network resolution, and bounds input size. The graph must still fit the 511-byte native Raft envelope; large models require a future definition registry. It does not claim BPMN conformance, automatic gateway expression evaluation, or human task lifecycle. Draft inspection and bundle editing use the same CLI. [Versioned BPMN document commands](BPMN-CONFORMANCE.md#w81-versioned-bpmn-documents)

DMN import supports one decision table, exact quoted string matches or wildcard, one output, UNIQUE/FIRST hit policy; no general FEEL evaluator. Deny-by-default role/assignee checks and worker handler interfaces are portable helpers, not an authenticated gateway. AI and human handlers can be supplied by a trusted host; the native operator protocol is still not an authorization boundary.

## W6 — portable builds

The portable C++ workflow regression program is built natively, with Emscripten for actual Chromium execution, and with WASI SDK 34 for Wasmer 7.4.2. WASI uses standard WASM exception handling. Initial native and Wasmer CI passed (48235215911); browser compilation passed but npm ci failed because frontend has no lockfile. The pipeline now uses the repository's pinned Playwright dependency via npm install. All three target jobs passed together in CI 48235349737. All three target jobs also passed in CI 48235422978, including the expanded portable Engine API checks and native benchmark. These are portable kernel tests with an in-memory store, not proof of replicated SQLite persistence in WASM. Full browser DB adapter, WASI SQLite VFS/network/crypto and production distributed runtime remain outstanding. JS is only test/browser host glue.

## W7 — temporal process intelligence

workflow-metrics DEFINITION VERSION TX VALID_AT reads the committed bitemporal event journal at both time coordinates, reports instance/completion/transition counts and per-edge mean effective-time dwell. workflow-simulate INSTANCE TX VALID_AT EVENT... uses the pinned historical graph and visible state and computes an alternate event path in memory without writes, external calls or policy changes. Both are local trusted diagnostics (not quorum-fenced or authorized); metrics has a 100,000-event result scan cap, simulation accepts at most 100 events. These are descriptive event-log metrics and deterministic what-if replay, not probabilistic forecasting, conformance checking or persisted scenario branches. workflow_benchmark measures 100,000 synthetic simulations and 200,000 event observations; run on controlled hardware before comparing targets. Native CI 48235422978 recorded 100,000 simulations in 27.8892 ms and 200,000 event observations in 89.5352 ms on its runner. These single-run in-memory microbenchmarks exclude SQLite, network and consensus. No performance guarantee.

## Integration gate

The workflow branch integrates the database host from `4059520`, including its authenticated client gateway, query kernel, membership and snapshot validation. The native workflow suites exercise the combined host over UDP and mTLS. Database and workflow tests build against the same kernel. The database cache tracks the workflow source files it compiles. The trusted workflow operator commands remain available. Phase 6.5 also requires authenticated, tenant-scoped start, signal and state lookup with durable receipts. [Database baseline](https://github.com/sjefvanleeuwen/wasm-db-cluster/commit/4059520281a378bf26042ad7c4ec91fa49ef8e46)


## Live workflow migration

The bounded, read-only linear-graph migration preflight and its compatibility/stale-checkpoint acceptance contract are described in [MIGRATION-PROPOSAL.md](MIGRATION-PROPOSAL.md). This slice only previews a mapping; it does not migrate running cases.
