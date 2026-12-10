# RaftDB development roadmap

Security-first, provider-neutral, temporal-by-default architecture. Keep core and frontend CI independent. Every feature requires tests; do not promote a build with failing checks.

| Phase | Deliverable | Status |
|---|---|---|
| 1 | Stabilize Raft, SQLite, persistence, snapshots and temporal SQL; verify native, WASM and browser pipelines | Core, cross-process persistence and browser deployment passed (150 tests/provider) |
| 2 | Identity provider, RBAC, ABAC, row/column and tenant policies, temporal grants, audit, secure execution boundary; authenticated transport and production host | PARKED — functional baseline accepted for continued development; 123 tests/provider and native security integration passed. Maintenance and regression fixes only; production hardening deferred |
| 3 | Language-neutral temporal relational algebra: selection, projection, interval joins, union/difference, grouping, graph traversal, integrity, planner | PARKED — functional baseline accepted; 150 tests/provider and native external-memory tests passed; synthetic benchmarks recorded. Maintenance and regression fixes only |
| M | C++/WASM migration of database runtime; native and portable WASM ABI, differential parity | Verified for the engine preview. Native C++/SQLite, WASI/Wasmer, and the Chromium dashboard use the shared engine. Cross-target tests compare temporal commands, queries and authorization with the JavaScript reference. See the [migration checkpoints](#migration-track-m--c-runtime-before-analytics). |
| R | Dynamic Raft membership, authenticated lifecycle, and recovery | Browser joint consensus and checkpoint recovery verified. Native and Wasmer tests cover authenticated membership, opt-in enrollment, rotation, signed recovery, and DNS routing. Physical multi-host and power-loss validation remain parked. |
| R4c | Distributed Key Vault and Secrets Management: encrypted versioned secrets, cryptographic operations, key providers, temporal authorization and audit | Planned — after R4b.3 distributed identity and transport verification; no vault implemented yet |
| 4 | C++ analytical provider, columnar temporal OLAP, vectorized execution, windows and materialized views | VERIFIED — columnar snapshot/interval aggregation, ROWS/GROUPS/RANGE windows, standalone and authenticated revision-pinned materialized views, and shared row/columnar profiles passed native, Chromium and Wasmer CI ([PR #5](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/5), [PR #6](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/6)) |
| 5 | Temporal ontology engine, semantic relationships and inference | Open separately in [PR #3](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/3) |
| 6 | Extended GraphQL and Prisma-style typed nested SDK | Planned |
| 7 | Governed AI agents, tool access, decision provenance and temporal context | Planned |
| Optional | SPARQL/RDF interoperability adapter | Planned |

## Engine preview verification

Source revision `a38792f2806e3bc38ff06e2003ef4bafd39de538` passed the local Ubuntu 24.04 regression run on native C++, Chromium and Wasmer. The preview archives and coordinated upgrade procedure are described in [PREVIEW.md](PREVIEW.md).

| Area | Verified evidence |
|---|---|
| Core and portable query engine | 186 of 186 tests on each SQLite provider. The native runtime also matched 100 command and query assertions against the WASM core and 100 against the JavaScript reference. Native tests covered filesystem persistence, historical queries, constraints, security, and analytical materialized views. |
| Chromium | Unified C++/SQLite WASM passed 100 cross-target assertions, analytical profiles, partition recovery, interrupted joint consensus, and IndexedDB restore. A separate browser fixture verified the authenticated identity dashboard against live native nodes. |
| Native and Wasmer identity | Verified credential proof, enrollment and rotation, exclusion before replacement, signed recovery, and startup fencing after approval expiry. Native transport tests exercised idle session invalidation and expired queued frames. Completion receipts survived compaction, snapshot transfer, restart, and recovery. |
| DNS peer routing | Both runtimes in the `60b1482` archive passed failover across three isolated Docker network namespaces. The former leader rejoined at a different IP under its existing DNS name, caught up by snapshot, and returned both historical revisions. |
| Packages and upgrade | The `60b1482` identity archive passed signed enrollment, promotion and restart using both extracted runtimes. Native and Wasmer three-node clusters upgraded from `6898062` to that archive with historical reads, retained identity operations and independent election records intact. |

The identity dashboard reached main in [PR #14](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/14). [PR #16](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/16) verified source-bound packaging and coordinated upgrades, and [PR #18](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/18) verified dashboard failover, write catch-up, and restart after retirement. Physical multi-host and power-loss validation are parked. Native database-level encryption remains deferred and R4c Key Vault is planned separately.

The coordinated identity upgrade preserves receipts that individual voters can recover from earlier snapshots or version 2 log entries. Voters that compacted different ranges before the upgrade can still install snapshots and agree on signed recovery checkpoint digests. Version 3 receipts travel with both.

## Rules
- Authorization is evaluated at current policy time and policy revision, independently of historical data query time. Auditors may inspect old policies only under current authorization.
- Deny by default, explicit deny overrides allow. No unfiltered SQL, analytics or exports through secured execution paths.
- Browser demos are not a security boundary: the browser owner can inspect memory and bypass JavaScript. Production must enforce policies in a trusted process with authenticated identity and network providers.
- Raft log order is authoritative; deterministic state-machine writes only after quorum. Preserve full temporal history across snapshots.
- Keep provider interfaces stable, test both native SQLite and SQL.js WASM, and test browser integration. Keep unimplemented production guarantees explicit.

## Acceptance checkpoints
1. Full existing core and filesystem suites pass, then Pages browser checks.
2. Policy changes and temporal permissions are reproducible; tenant/row/column enforcement before joins or aggregates; audit and denial tests. Authentication, storage security and authenticated transport require separate production verification.
3. Query AST supports snapshot and interval semantics with explicit half-open boundaries, deterministic joins and grouping, and tests for time travel and policy isolation. Optimizer and temporal referential integrity follow the initial algebra.

## Phase 2 feature freeze

Phase 2 is parked as of 2026-12-09. Continue running all security tests and fix regressions or newly identified security defects; do not add discretionary security features during phase 3. Revisit before production exposure: independent security review, certificate lifecycle, direct KMS integration, distributed audit aggregation, cluster-wide tenant quotas, operational hardening and resource isolation for untrusted queries. The accepted development baseline is not a production security certification. Phase 3 is also parked; the C++/WASM migration is the next major development priority.


## Phase 3 feature freeze

Phase 3 is parked as of 2026-12-09. The verified development baseline includes bitemporal scans, indexed scalar attributes, temporal relational and graph operators, uniqueness and foreign-key coverage constraints, bounded authorized delete cascades, SQL-to-algebra compilation, adaptive and bounded DP join planning, and optional encrypted external-memory sorts, joins and grouping. Core CI passed 150/150 tests with native SQLite and 150/150 with SQL.js WASM, additional native integration checks, and Pages deployment.

Continue regression testing and repair correctness/security defects. General range indexing, additional cascade actions, full SQL compatibility, unrestricted external-memory execution and production-scale validation remain deferred. Phase 3 is functionally accepted for further development, not certified production-ready.

## Deferred performance optimization track (P)

Separate cross-cutting workstream; do not start solely because phase 3 is parked. Coordinate with phase 4's analytical provider and begin with measured baselines. Preserve portable provider boundaries and correctness, authorization and durability.

| Priority | Optimization | Acceptance evidence |
|---|---|---|
| P1 | Establish reproducible comparative benchmarks | Indexed current and historical reads, in-memory vs encrypted spill operators, native vs WASM, distributed write latency/throughput; report p50/p95/p99, CPU, peak RSS, dataset sizes and hardware |
| P2 | Vectorized batch execution | Typed-array batches, selection vectors, batched policy-filtered scans, vectorized expressions and aggregates; measure throughput and memory against row engine |
| P3 | Native C++ / WebAssembly computational kernels | Replaceable join, sorting and aggregation kernels with low-copy ABI; native and WASM differential tests and benchmark evidence before default adoption |
| P4 | Columnar analytical storage and execution | Derived, revision-aware columnar projections with explicit freshness and rebuild semantics; retain SQLite/Raft as authoritative transactional store; preserve tenant and field authorization |
| P5 | Parallel query execution | Bounded worker/thread execution for independent partitions, scheduling and merge, cancellation and memory quotas; verify deterministic temporal results and isolation |
| P6 | Raft batching and group commit | Batch compatible commands and durable writes; preserve quorum-before-ack, log ordering, transaction atomicity, idempotency, and crash recovery; benchmark throughput/latency trade-offs |

Other deferred optimizer work: cost-aware operator selection (in-memory vs spill), general range and composite indexes, richer statistics and correlation estimates, wider join search, reduced serialization/copying, buffered encrypted spill I/O and additional external-memory operators. Select changes by profiling rather than rewriting the engine wholesale.

### Measured starting point

CI run 48225089024, commit 0ae945a, Linux x64 / Node.js 22.23.5, synthetic iterator workloads, encrypted local filesystem, one execution per case:

| Workload | Input | Elapsed | Output |
|---|---:|---:|---:|
| External sort, top 10 | 12,000 | 262.92 ms | 10 |
| External group | 12,000 | 414.70 ms | 101 |
| External join | 12,100 total | 358.11 ms | 100 |

Sort run buffer peaked at 256 rows with 47 merge heads; join build block peaked at 5 rows for this particular distribution. These are isolated operator measurements, not end-to-end distributed query latency, production capacity, or comparative speedups. Future benchmarks must use multiple runs, controlled datasets, and explicit hardware/configuration. No performance target is assumed without user approval.

Phases 2 and 3 remain frozen for feature expansion. The Phase 4 engine and profiling fixtures below cover columnar aggregation, windows, and materialized views. The remaining cross-cutting optimization work stays on this track. Security regression checks remain mandatory.


## Migration track M — C++ runtime before analytics

M1 ported the relational kernels. M2 added native query planning and streaming execution. M3 added temporal mutation, integrity and authorization. M4 consolidated the shared C++/SQLite runtime and the native, WASI/Wasmer, and Chromium hosts. Software verification covers local persistence, authenticated distributed queries, snapshot transfer, and historical recovery. The JavaScript reference remains available for differential testing and the legacy server retains its existing capabilities. See [PREVIEW.md](PREVIEW.md) for supported preview deployment modes.


### Required portable targets

Preserve browser WebAssembly execution and the separate frontend/Pages regression pipeline throughout migration. Native C++ and WASI/Wasmer are additional deployment targets, not replacements. Use the same portable C++ engine source and replaceable filesystem, networking, clock and crypto adapters. Browser-host JS may remain for browser API integration; do not treat a browser owned by an untrusted user as a production security boundary. Do not mark migration complete until feature parity is verified across the intended targets.


### Deferred native encryption at rest — NOT IMPLEMENTED

Native application SQLite data, Raft journals and snapshots remain plaintext at rest. Mutual TLS protects peer traffic in transit. The JS-hosted runtime retains its encrypted storage support. The whole-image AES-GCM proposal was deferred because it would serialize and rewrite the SQLite image after each durable commit. Future at-rest options need durability, recovery, latency, and throughput measurements.


### JavaScript feature freeze — unified C++ runtime default

The unified Emscripten browser, native executable, and WASI/Wasmer runtime share the C++ engine. The default browser loads the unified engine, and the legacy dashboard remains available separately. The JavaScript reference lives under `reference/`; root compatibility shims support existing tests and the legacy server. Native encryption at rest, per-commit browser durability, secured native external-memory execution, remote deployment, and production hardening remain deferred for the functional migration baseline. Phase 4 uses the shared runtime.


## R — Dynamic Raft membership (requested 2026-12-09)

- R1: shared C++ joint-consensus implementation compiled into the unified browser target, seven addressable slots, three to seven voting members, one change at a time. Joint entries require old and new majorities; final entry follows committed joint configuration. Membership is part of the durable log and snapshots, not a JS-selected quorum.
- R2: browser learners catch up before promotion. Dashboard adds/removes nodes, shows dynamic quorum and membership transition state, and arranges replica cards and network links dynamically. Removed identities retain their journal before rejoin. Online follower removal only; direct serving-leader or offline removal and membership authorization are deferred.
- R3: snapshot catch-up, joint majority safety, dynamic elections, removal/rejoin, checkpoint recovery and migration of legacy browser journals passed the expanded gates described below. The browser runs a local network simulation.
- R4: authenticated native and WASI membership and DNS-based peer addressing are verified in the supported preview. The identity lifecycle and recovery gates below record the experimental coverage.

### R3 — interrupted membership recovery

R1/R2 passed core 48289964794, Pages 48290306405 and WASI 48290306720. Persist the browser's pending add/remove intent separately from the authoritative C++ membership log, provide an explicit Resume membership change control, and retry only against an elected leader and matching configuration. Checkpoint version 3 retains intent; v1/v2 remain readable. An outgoing leader elected during a joint transition may finish replicating the final configuration; it steps down after final commit and cannot accept fresh writes once excluded from its latest configuration. Add native C++ kernel assertions for dual-majority intersection, outgoing-leader finalization, snapshot configuration and v2 journal conversion, plus actual browser partition/restart tests. Expanded gate passed (48296056682, 48296378444, 48296378562), including 1,530,368 quorum intersections. This is not a formal proof of Raft.

### R4a — Pre-authorized authenticated dynamic native/WASI deployments

Separate opt-in dynamic binaries use the shared joint-consensus C++ kernel with seven pre-pinned TLS identities and a persisted initial voter count (3–7). Trusted local operator `membership` and `membership-propose MASK` commands expose progress and propose one change. New processes start as learners outside the initial set; promotion requires matched committed log. The Wasmer sidecar authenticates all slots, while only its guest controls votes and commits. Snapshot membership is validated and persisted in all dynamic hosts. Dynamic transport manifests bind initial voters and pins and cannot reopen fixed journals. Fixed binaries remain unchanged. Actual TLS process tests cover 3→4→5, minority denial, leader failure, removal/rejoin, snapshot/history, restart and bootstrap mismatch. R4a passed core 48298813782, Pages 48299209834 and Wasmer 48299209850. R4b remains planned: authenticated enrollment and certificate rotation/revocation, multi-host discovery, explicit offline/leader removal, distributed lost-disk identity fencing, administrative authorization and production deployment. Never recreate a previously voting identity from an empty database or share a pin/key across clusters. Native encryption at rest remains deferred.

### R4b.1 — Independent local identity registry

Dynamic native and Wasmer hosts now require a private, persistent registry directory separate from the SQLite data volume. A per-slot exclusive lease and fsynced enrollment record bind the absolute database path, runtime, initial voter count, port and seven certificate pins to a random token stored in the Raft database. Default startup is resume only. Explicit new enrollment is permitted only for an absent database and previously unenrolled slot. Explicit adoption is limited to intact R4a journals without an existing binding, not lost-disk recovery. Missing, empty or mismatched journal/token fails before Raft participates. The Wasmer sidecar owns the external registry and the guest validates the token; no database execution in the sidecar. Actual TLS process tests cover duplicate use, loss of a database, forbidden re-enrollment, token mismatch and adoption. CI pending. This is a local administrative guard, not distributed identity epochs, stale-backup fencing, anti-rollback storage or certificate lifecycle. Do not delete the registry, reuse credentials elsewhere, or restore a stale journal. Failed/incomplete enrollment fails closed and requires operator investigation. R4b.2: administrative membership authorization and guarded transition API; R4b.3: distributed identity epochs and certificate enrollment/rotation/revocation, remote discovery and production recovery. Phase 4 analytical work remains separate.

### R4b.2 — Authenticated administrative membership API

R4b.1 native identity and dynamic membership tests passed in core run 48300281256; browser and Wasmer verification still pending at implementation time. The shared dynamic host now accepts `membershipStatus` and `membershipPropose` through the existing authenticated HTTPS execute endpoint. Both require a fresh committed secFence and current security-admin role. Proposals require an expected voter mask and committed configuration index; reject stale requests, competing/pending configuration, outgoing leader removal and intervening log appends after authorization. Wait for a new learner to acknowledge the authorization fence before proposing. HTTP 202 explicitly means accepted but not committed; poll fresh authorized status for final configuration. The replicated security fence records actor and intended target/configuration in the receipt, not a completion receipt. Native and WASI use the same C++ handler; the sidecar still only authenticates and transports. Trusted stdin remains privileged; fixed binaries do not expose this API. Tests cover revoked/ordinary users, expired tokens, stale configuration, accepted proposal, durable intent and minority denial. CI pending. No claim of durable idempotency keys or distributed membership admin audit completion. R4b.3 distributed identity epochs, certificate lifecycle and remote discovery remain planned.


#### R4b.3a–g — Distributed identity and certificate lifecycle acceptance gates

See the engine preview verification above for the current experimental software evidence. The following entries preserve the development and acceptance history.

- **R4b.3a:** stable cluster/slot identity, monotonically increasing replicated credential epoch, compare-and-set transitions, snapshot and journal replay. Do not equate an epoch counter with fencing. A stale voter must be unable to form or contribute to a quorum after replacement.
- **R4b.3b:** authenticated enrollment of non-voting learners; proof of possession, cluster-bound certificate and unique key, committed authorization before admission.
- **R4b.3c:** staged certificate rotation with bounded overlap, durable activation and rollback rules. Preserve quorum; never allow two independently running voters for one slot.
- **R4b.3d:** committed revocation, session termination and invalidation of already queued frames; recheck authorization at delivery. Define fail-closed behavior under partition and expiry.
- **R4b.3e:** explicit authenticated endpoint configuration and discovery; bind endpoints to cluster and identity, never authorize membership from discovery alone.
- **R4b.3f:** lost-disk recovery requires removal of the old voter under joint consensus, independently fresh identity/key, learner catch-up and explicit promotion. No automatic reuse of an old voting identity, even with a restored local token.
- **R4b.3g:** read-only dashboard lifecycle visibility first; existing authenticated administrative endpoint for mutations. Test native/WASI parity, restart, snapshot, duplicate processes, stale credentials, queued frames, leader loss, partitions, minority denial and rolling rotation. Keep fixed-pin deployment compatible. Record actual CI runs before marking complete.

Implementation ordering: identity state and persistence first, then authenticated admission and transport enforcement together; do not activate replacement or rotation until the distributed fencing and recovery gates pass. Private keys remain host-local; the WASI guest owns consensus decisions. No new JavaScript consensus or certificate policy.

R4b.3 implementation increment: standalone C++ `identity-lifecycle.h` and `identity-lifecycle-test.cpp` added (504e8fe, b2ac1bb). Deterministic compare-and-set epoch transitions and staged credentials are implemented in isolation; not wired into Raft, persistence, TLS or dashboard. Tests authored, execution not verified. All acceptance gates remain open. The conservative model forbids activation/revocation of active voters; rolling rotation protocol remains to be implemented. Historical credential reuse prevention and cluster binding are outstanding.

R4b.3a snapshot increment (0966d74, 74b8f12): canonical 515-byte versioned identity registry encoding and atomic structural validation, with round-trip, malformed-state, duplicate-pin and replay assertions. Standalone only; snapshot authenticity, cluster binding, anti-rollback and Raft journal/snapshot integration remain outstanding. Test execution not verified.

R4b.3a command increment (88101ce, 169c9dd): canonical 46-byte versioned identity command encoding/decoding and apply_committed interface, with malformed-command, replay and 64-bit epoch assertions. Interface assumes authorized committed input; no live Raft integration or transport enforcement yet. Test execution not verified.

R4b.3a kernel increment (1405124): opt-in RAFTDB_IDENTITY_LOG_EXPERIMENT internal identity log tag, canonical payload validation on append/restore, trusted-host proposal entry point and committed event carrying membership at entry index. Identity entries do not affect application arithmetic. Existing build targets do not enable the experiment. Host registry application, snapshot integration, authorization, transport enforcement, tests and CI verification remain outstanding. Do not enable this experiment in a deployment.

R4b.3a host increment (794778c): experimental shared native/WASI host consumes committed identity events, captures canonical registry bytes in snapshots, validates incoming registry state, restores the durable snapshot and replays retained committed identity commands. Snapshot installation publishes registry state after SQLite commit. A separate experimental transport manifest prevents ordinary/experimental journal interchange. Stale or disallowed transitions are deterministic no-ops; no public proposal API, bootstrap credential initialization, historical pin reuse prevention, cluster binding, anti-rollback or transport authorization is implemented. No build target enables the feature; compilation and tests remain unverified. Do not deploy or mix experimental and ordinary peers.

R4b.3a genesis/history increment (6db9d64, 3004630): standalone explicit cluster genesis and bounded 256-fingerprint historical registry; retired and cancelled fingerprints cannot be reused. Canonical experimental snapshot version 2 persists cluster identifier and fingerprint history. Capacity exhaustion fails closed. Cluster mismatch is rejected by restore when the expected cluster is already established. Host bootstrap wiring, independent expected cluster validation at snapshot reception, cluster-bound command authorization, key reuse detection (distinct from certificate fingerprint reuse), distributed fencing and build/test verification remain outstanding. Experimental v1 snapshots are intentionally not migrated; no production format changed. The 256-entry bound is provisional and not suitable for unrestricted long-lived rotation.

R4b.3a startup binding increment (8b6ae4b, 05327af, 7e4f5c9, cce130f): experimental native and sidecar require an explicit nonzero 64-hex RAFTDB_CLUSTER_ID; the guest receives it as a separate launcher argument. Genesis loads seven pinned fingerprints; local registry and journal manifests bind the cluster identifier, and snapshot decoding checks the independently configured expected ID. Experimental transport startup rejects duplicate public-key digests among pinned certificates. This is not peer handshake cluster binding, historical public-key reuse prevention, or live credential authorization. Ordinary targets do not enable the experiment. Experimental journal format v2 does not migrate v1. Compilation and integration verification pending; local checkout unavailable in current environment.

R4b.3 verification increment (b99cc30, 47f1b3c): added actual Raft identity kernel commit/replay assertions and dedicated non-deploying identity CI workflow. It runs lifecycle/kernel tests with ASan/UBSan and compiles native host, sidecar and native-toolchain WASI pipe host. Actual wasm32 execution, process-level TLS and recovery tests remain separate gates. No enrollment API or production activation added. Do not mark verified without successful workflow results.

R4b.3 verification: experimental identity CI run 48347137832 completed successfully, including ASan/UBSan lifecycle and Raft kernel tests and native, sidecar and native-toolchain WASI pipe compilation. New increment (ed3996a, 9b115b9, 236ef85) exposes read-only identity registry metadata through the existing quorum-authorized membership status and adds real native TLS process tests for genesis fingerprints, learner snapshots and restart recovery to experimental CI. The new increment is not yet verified. No certificate admission/rotation API or distributed transport enforcement enabled; actual WASI execution and dashboard remain outstanding.

R4b.3b proof increment (f1bd2f4, cca0059, faa7803): host-side OpenSSL certificate fingerprint/public-key fingerprint extraction and proof verifier. Canonical 118-byte signed message binds cluster, slot, expected epoch, operation, certificate, nonce and expiration; validates direct trust path, TLS purposes, time and RSA-PSS/ECDSA/Ed25519 signatures. Regression tests exercise actual ECDSA signatures, wrong keys, altered challenges, expiry, untrusted CA and reissued certificate fingerprints. No challenge issuer/consumption, authenticated mutation endpoint, replicated public-key history, sidecar proof bridge or live admission is enabled. Verification of this increment pending; RSA/Ed25519 tests still outstanding.

R4b.3b challenge increment (661a118, 50c0e1c, 42276f4): bounded process-local OpenSSL random challenge store, authenticated actor binding, atomic single-use consumption before verification, wall and monotonic clock expiry, restart invalidation. Tests cover replay, wrong actor, failed proof consumption, concurrent consumption and capacity. Previous cryptographic CI run 48349844042 passed; new challenge increment verification pending. Challenge issuance and consumption are not yet exposed through an authenticated endpoint; replicated public-key history, sidecar integration and transport enforcement remain outstanding.

R4b.3b proof API increment (51a4c88, 73496ba, a544a93): previous challenge CI run 48350416023 passed. Experimental native HTTPS execute exposes identityChallenge and identityVerify after a fresh committed secFence and security-admin policy check; validates transition eligibility, bounded DER/signature input, single-use proof and CA. Compact identityIntent records authorization intent only; no certificate/signature bytes replicated. Proof success explicitly reports admissionEnabled:false and committed:false; no registry mutation or transport activation. Real-process tests cover RSA-PSS, role denial, stale epoch, nonce replay and audit. New CI pending. WASI guest parses replicated audit intent but proof endpoints remain native-only; sidecar proof bridge, historical public-key registry, authenticated mutation and distributed fencing outstanding.

R4b.3b public-key history increment (7677a50, 571b72e, d7e2079, faa34ee, 9987d33, d5fe0ce, 6c024e4, c034cca): previous proof API CI 48358713163 and core CI 48358713299 passed. Experimental identity command v2 is 78 bytes and snapshot v3 preserves paired certificate/public-key fingerprints for all historical credentials; rejects reused keys even with a different certificate. Genesis and durable manifests include initial public-key fingerprints; native/WASI sidecar/guest pass and validate matching manifests. Proof-only API checks candidate certificate eligibility before challenge issuance and verified public-key eligibility after proof. Live RSA-PSS reissued-certificate regression added. New tests and compilation pending. Experimental format v2 databases are intentionally incompatible with v3; ordinary production formats unchanged. No live credential mutation, WASI proof endpoint or dynamic transport enforcement enabled. The 256-entry bound remains provisional.


### R4c — Distributed Key Vault and Secrets Management (planned)

Goal: provide a native RaftDB vault with portable C++/WASI interfaces, bitemporal metadata and audit, and optional external KMS/HSM/TPM providers. Do not equate the R4b certificate fingerprint registry with a secrets vault. R4c depends on verified R4b distributed identity, authorized transport and recovery; Phase 2/3 freeze otherwise remains in force.

| Work package | Scope | Acceptance gate |
|---|---|---|
| R4c.1 | Threat model, vault resource schema, tenant namespaces, provider ABI and authorization | Explicit trusted process/guest boundary; deny by default; no browser security boundary; no plaintext in log or audit |
| R4c.2 | Envelope encryption and versioned secret storage | AEAD with unique nonces, authenticated cluster/tenant/resource/version context, wrapped per-resource data keys, quorum-committed ciphertext only; tamper and recovery tests |
| R4c.3 | Key provider and cryptographic operations | Host-local protected root of trust, provider-neutral generate/wrap/unwrap/sign/verify interfaces; non-exportable keys by default; no unencrypted root key in database; development provider explicitly non-production |
| R4c.4 | Secret lifecycle and key rotation | Create/read/version/disable/revoke/rotate, compare-and-set and idempotency, controlled expiry, rewrap/re-encryption, crash-safe recovery and backup/restore; external side effects reconciled, not replayed |
| R4c.5 | Temporal governance and audit | Current authorization governs every historical read; historical metadata and policy provenance without returning revoked/deleted secret material; audit never contains plaintext or private keys; explicit crypto-erasure and retention semantics |
| R4c.6 | Certificate/PKI management | Integrate R4b lifecycle, certificate expiry and renewal, external CA first; optional internal CA requires separate threat model, issuer-key isolation and revocation tests |
| R4c.7 | API, dashboard and cross-platform verification | Native and real Wasmer verification, browser demo uses non-sensitive fixtures or trusted backend API only, provider parity, partition/failover/recovery, cross-tenant denial, malicious input, leak and rotation tests; independent security review before production |

Architecture decisions: Raft replicates ciphertext, wrapped keys, version metadata and authorization/audit decisions, not plaintext secrets or root/private key material. Encryption, randomness and external cryptographic operations happen at the trusted provider boundary; state machine applies deterministic committed records. Root-key bootstrap, quorum availability, loss/recovery, and external provider outages must be designed explicitly. Do not claim cryptographic deletion if historical replicas/backups can still decrypt data. An internal vault cannot be its own sole root of trust. Existing fixed-pin/native/browser deployments remain compatible. No new JavaScript security or consensus logic.

### Bundled delivery plan (replaces micro-step handoffs, not existing acceptance gates)

- **Batch A — Finish R4b.3a–b:** verify current public-key history, implement WASI proof parity, authenticated and audited credential proposals, deterministic application/recovery and end-to-end enrollment tests. Admission stays disabled until Batch B safety gate.
- **Batch B — Finish R4b.3c–f:** committed transport enforcement, session and queued-frame invalidation, rolling rotation, revocation, secure multi-host endpoints, safe removal/replacement and lost-disk fencing. Test stale/partitioned identities, dual quorum transitions, loss of leader, rollback and restart. Do not enable live credential mutations until enforcement and recovery guarantees pass.
- **Batch C — Finish R4b.3g:** dashboard/API status, real native/WASI/Wasmer regression, browser compatibility, operations and recovery documentation; record CI evidence and outstanding limitations.
- **Batch D — R4c.1–3:** vault threat model, encrypted persistence, provider interface and cryptographic operations with tests.
- **Batch E — R4c.4–5:** vault lifecycle, rotation, temporal authorization and audit with recovery tests.
- **Batch F — R4c.6–7:** PKI integration, dashboard and full cross-platform verification, operational guidance and independent review gate.

Delivery policy: treat each batch as a single work package rather than requiring a user decision at every small commit. Where tooling permits, group logically related changes, run regression gates, fix failures and continue within the same work session. Stop before unsafe activation, destructive migration or materially new architectural commitments; report exact commits, test evidence, blockers and next batch. Pending CI is not a pass. Never mark a milestone complete based on a standalone component or a plan alone.

#### Batch A — shared proof service and authenticated inert staging

Baseline verification: public-key history experimental CI 48360212043 and core CI 48360212059 both passed.

Implementation increment (011e67a, 822e477, 81ecea3, b6471d7, 654ed44, 1671845, 4f6bc3c, 487a8ba): native and WASI sidecar share a host-side certificate proof service. The guest issues an internal proof ticket only after a fresh committed security-admin fence, and consumes a stage ticket only if the exact actor, nonce, term, authorization revision, slot, expected epoch and verified certificate/key fingerprints match. The new identityStage HTTPS operation can commit inert staged credential metadata through the actual Raft identity log. No active TLS pin, voting identity, certificate admission or transport authorization changes. HTTP 202 is acceptance, not commitment; poll authenticated membershipStatus. Durable intent is retained; a separate immutable completion audit is still outstanding. The existing pre-pinned genesis occupies all seven slots; enrollment of unconfigured slots and live activation remain disabled.

The real native TLS regression step in run 48361496108 passed, including authenticated staged-credential commitment, exact intent, unchanged active pins, learner snapshot and restart recovery. Full native/sidecar-to-pipe CI run 48361516126 and core run 48361584557 were still in progress when recorded. Actual wasm32/Wasmer regression is now included in the existing Wasmer CI workflow and must pass before Batch A verification closes. Experimental binaries are not published as production artifacts. No additional dependencies or JavaScript introduced.

Batch A status: implementation advanced through authenticated staging and shared proof bridge; verification pending, not complete. Batch B remains gated on verified transport enforcement and distributed identity recovery before any activation or live certificate substitution.

#### Batch B — committed fixed-pin transport policy, static endpoints and local security floor

Batch A native/pipe CI 48361516126 and core CI 48361584557 passed. Downstream Wasmer workflow was skipped; a separate experimental push-triggered Wasmer job now builds the pinned SDK/SQLite and tests actual guest execution.

Implemented (daaf9ed, ae67669, c0296e2, cbe8d0b, a7d66d9, ee55ca1, b111adf, 3184fb4): cluster-specific TLS ALPN, fail-closed authorization of the original pinned certificate subset derived from applied identity state, per-policy generation invalidation of sessions and queued frames, and explicit seven-slot IPv4 peer endpoint configuration. Real TLS and native/pipe process regression run 48363115929 passed. This does not allow replacement credentials or prove partitioned old-quorum fencing. Static addresses are not automatic discovery.

Implemented (74acdef, 5c0bb50, 578b263, 0f38160): authenticated identityCancelStage with epoch/fingerprint CAS and retained credential history. Run 48363316166 failed on ambiguous C++ Change type; corrected by 0f38160, fresh verification required.

Implemented (a2c12ad, 24ece7a, 574364b, 5f65e11): independent local token-bound monotonic security floor for per-slot epochs, committed configuration index and nonexpanding permitted fixed-pin mask. Native and WASI sidecar check fully replayed state before opening the transport gate; atomic fsynced publication precedes policy enablement. Experimental adoption and missing-floor resume denied. Real stale database backup and missing floor regressions added; not yet verified. No automatic migration of earlier experimental databases. Ordinary modes unchanged. This is not a distributed vote/term fence or protection if both volumes are rolled back.

CI workflow (ee5f2b0, 5a5a02d) now directly schedules actual Wasmer verification, including pinned SQLite build; security boundaries documented (570d3a9).

Batch B remains partial. No active credential rotation, live revocation, automatic discovery, remote multi-host verification or lost-disk voter replacement enabled. Need verified current CI plus a safe distributed reconfiguration/replacement protocol and adversarial partition tests before admission/rotation can be enabled. Existing fixed-pin TLS enforcement only narrows credentials; experimental APIs expose stage/cancel, not activation. Batch C and R4c remain planned.

#### Batch B — permanent excluded-slot retirement and spare-slot replacement

Verified baseline: experimental identity run 48364058410 passed both native/pipe and actual Wasmer jobs; Core CI 48364058426 passed. Batch A runtime verification is closed (proof-only enrollment and inert staging scope). This also verifies the previous fixed-pin policy, cancellation and local security-floor increment.

New implementation (95cb441, 70e594d, 244f677): identityRetire allows authenticated irreversible revocation only for a non-voting slot under a stable committed configuration with exact active fingerprint and epoch. Both authenticated and trusted operator membership proposals reject retired/unauthorized slots. The allowed fixed-pin mask is exposed in membership status. A removed slot may be permanently retired and replaced with a different pre-pinned learner; no same-slot reuse. Native/pipe integration job in run 48366182507 passed for this increment; actual Wasmer job pending.

Additional hardening (3547714, d179218, a511b21, 8582573): incoming and durable identity snapshots must extend the locally trusted certificate/key history, preserve epochs and revocations, and reference only authorized fixed-pin voters. Published committed membership cannot contain unauthorized pins. Tests now stop an old voter before removal, retire it using the surviving quorum, restart the stale former voter with its old configuration, check denial of fresh writes/re-promotion and add a separate pre-pinned learner. Latest experimental CI 48366472868 pending. Recovery and security docs updated (6f6b187, ad1f468).

Batch B is partial: bounded spare-slot replacement and permanent retirement implemented experimentally. There are seven pre-pinned slots; retirement consumes a slot permanently. No general same-slot replacement, dynamic certificate admission, unlimited rolling renewal, automatic discovery, actual remote-host verification or recovery after quorum loss. An intact local floor and a healthy non-Byzantine quorum are prerequisites; no claim of Byzantine tolerance or fencing a partition with compromised/duplicated voter credentials. Continue with a verified distributed admission/replacement design before enabling new active pins. Batch C and R4c remain planned.

#### Batch B — independent Raft hard-state floor and exclusive credential replacement primitive

Verified baseline: experimental runs 48366182507 and 48366472868 passed native, pipe-host and actual Wasmer jobs, including permanent retirement, spare-slot replacement, monotonic snapshot checks and stale former-voter isolation.

Implementation (b010b53, dece7a7, 996d67b, 8cec421, 8b3bf11, 1511c89): independent token-bound Raft hard-state floor records term, vote and committed index. Rejects term/commit rollback, forgetting or changing a vote within the same term and missing records on resume. Native host fsyncs the independent record after durable SQLite persistence and before dependent messages; trusted WASI sidecar processes the guest hard-state publication before forwarding outbound frames. Startup validates fully restored state before enabling transport. Real-process tests restore an earlier backup with unchanged credential/config metadata but an older ordinary commit, and test missing floor. Standalone sanitizer test covers same-term double vote and restart. Native/pipe jobs in 48369104375 and 48369224572 passed; actual Wasmer jobs pending at recording. Older experimental databases without a hard-state floor are intentionally not migrated. Ordinary deployment modes unchanged. Fsync overhead not benchmarked.

Implementation (1354710, 1aeb786, 89165ed, bfcaff7): native transport supports a trusted exclusive active certificate/public-key map, rejects duplicate active credentials and gates local send/receive if the supplied local key does not match the authorized slot. Credential-map updates invalidate generations even when membership mask stays unchanged. The immutable genesis pins remain separately available. Isolated real TLS tests exercise alternate CA-signed certificate, invalid duplicate key, rejection of prior certificate and queued frames, and new certificate round trip. Live runtime still publishes fixed pins only; no replacement publication or restart with replacement key enabled through the Raft API. Latest experimental CI 48369629565 and Core CI 48369629703 pending. Security boundary documented in c7600fb.

Remaining Batch B design gate: same-slot rotation must separate exclusion from voting, durable authorization of the new credential, retirement of old sessions, restricted non-voting catch-up and explicit promotion. A staged key cannot gain consensus access just by proving possession. The replacement must not send votes or leader RPCs from stale membership; a protocol for securely delivering committed identity/configuration state to the replacement is still required. Do not equate transport primitive verification with distributed rotation verification. No fully automatic discovery or arbitrary lost-disk re-enrollment; no simultaneous database+independent-record rollback protection. Batch B remains partial. R4c remains planned.

#### Batch B — opt-in same-slot rotation with retained journal

Verified baseline: hard-state native/pipe and actual Wasmer run 48369224572 passed. Replacement transport regression initially failed compilation due to missing PEM_read_X509 argument; corrected in f483f15, full experimental run 48370155714 passed.

Implementation (726b056, 6d3c602, 8323407, 52f23aa, 41407f1, 8c67977): separately provisioned RAFTDB_ROTATION_EXPERIMENT=1 uses exclusive committed active certificate/key map and distinct TLS ALPN, database and local identity bindings. Authenticated identityActivate requires stable committed exclusion and exact staged fingerprint/epoch. Same-slot replacement may resume only its intact independently fenced journal, with either the committed active credential or its own staged credential under stable non-voting membership. A staged local credential accepts only append/snapshot RPCs from locally known committed voters, emits only replication acknowledgements, cannot initiate elections or serve leader API requests, and becomes normally eligible only after applying activation. Other peers never authorize staged keys. The old certificate is denied by updated transport policy. Non-genesis credentials cannot initialize a fresh journal. No mixing or automatic migration between experimental modes.

Additional safeguards (9c94b1c, f6c52ff, 49d83fe, fc3f733): credential activation and retirement reset per-slot match/next/offset/election acknowledgements so the previous key cannot supply replication progress for the replacement. Rotated learner promotion requires the authenticated membership API and a fresh committed fence acknowledged after credential change; legacy operator promotion is rejected. Tests (56b190e, b948e03, 94aea99) cover rotation policy, exact activation, stale key denial, snapshot catch-up, explicit re-promotion and restart across native, pipe-host and actual Wasmer. Docs f29cd25 and 59814b3 record the trust boundary and retained-journal procedure.

CI 48370957376 compiled the new paths and passed focused policy tests and the isolated real TLS replacement test, but failed a legacy stale membership CAS assertion in the native integration and an activation replay denial assertion in Wasmer. The precise unexpected HTTP statuses were not captured in those tests. Improved leader-aware denial assertions (83d75c7, b3b6dc3) retry only transient 503 for known-invalid requests and continue to require exact rejection; all other responses fail with diagnostics. Run 48371304248 was still exercising rotation, and latest experimental CI 48371796912 / Core CI 48371796859 were pending when recorded. Do not mark the new rotation protocol verified until all gates pass.

Remaining: automatic discovery, actual remote-host verification, general dynamic enrollment and same-slot lost-disk reconstitution. The controlled rotation mode requires a retained journal with committed exclusion and staged credential; no in-place private-key reload, no Byzantine or copied-key guarantees and no recovery after quorum loss. If these conditions are not met use a separate pre-pinned spare. Batch B remains incomplete; Batch C and R4c remain planned.

#### Batch B — DNS-based discovery, verified controlled rotation and offline recovery proof

Verified rotation baseline: Core CI 48371796859 passed, native and pipe-host job 48371796912 passed; its Wasmer job failed on retired-slot re-promotion denial without recording the HTTP response. Commit 42f92b5 makes known-invalid administrative request checks resolve the current leader, retry only transient 503 and require exact expected 403/409, logging any other response. Full experimental run 48374482141 passed native, pipe-host and actual Wasmer rotation, including same-slot activation, stale-key denial, retained-journal catch-up and explicit re-promotion. No claim that all prior failures were conclusively diagnosed.

Implemented DNS-based address discovery (3b10474, e7314aa, b3935a8, 794ebdb, 578f07b). Configured immutable slots may have IPv4 or DNS endpoints; DNS resolution on outbound writer threads is cached, bounded to eight addresses and retried on reconnect. Local DNS slot requires separate numeric RAFTDB_PEER_BIND. Authentication remains exact cluster ALPN, active certificate/key and slot, independent of routing. Wrong-slot DNS/numeric alias tested over real TLS. Full experimental run 48374763716 passed native/pipe and actual Wasmer, including the discovery parser/resolver tests. libc resolver latency depends on system configuration; existing sessions are not forcibly disconnected on DNS changes. No automatic membership admission, IPv6 or DNSSEC support.

Added cross-interface integration gate (4663fd7, 7881a30, 98e41d6): independent Linux network namespaces, veth bridge, non-loopback peer addresses and local DNS-name mappings; real C++ mTLS round trip across namespaces. Latest CI pending; this is not physical multi-host or full cross-namespace Raft verification.

Offline recovery proof (576d98f, 38b296b, 4a52658, 31961a1): canonical 238-byte recovery manifest, external independently configured recovery-authority signature and majority endorsements by authority-attested current active voters. Verifies excluded target, replacement epoch/key, snapshot and registry digests, independent epoch/config/commit/term floors, retained previous credential history, expected nonce, expiration and distinct voter signatures. Tests include tamper, wrong authority, duplicate signer, insufficient quorum, stale floors and wrong key. Initial CI 48375197623 failed compilation of the recovery test due to missing <string>; fixed in 31961a1. Latest experimental CI 48375601809 pending. The separately trusted recovery authority is a deliberate conservative design choice; the verifier alone cannot prove that a supplied configuration is current. No authority provisioning, endorsement endpoint, durable recovery nonce consumption, snapshot export/import, safe fresh non-voting journal installation or same-slot lost-disk admission is implemented. Existing blank-disk prohibition remains. Security and recovery documentation updated (07bb724, 256a52e).

Batch B status: controlled retained-journal rotation and DNS address discovery verified experimentally; actual isolated-network test and offline recovery proof verification pending. Same-slot lost-disk recovery and general unconfigured credential enrollment remain incomplete; bounded separate spare-slot replacement is the verified alternative. Batch C and Key Vault R4c remain planned.

#### Batch B — committed recovery checkpoint, durable nonce and non-bootable atomic staging

Baseline: corrected proof compilation/sanitizer stage and actual Wasmer job in 48375601809 passed; its identity-network job passed real DNS/mTLS over separate Linux network namespaces. The native/pipe job failed intermittently while waiting for an offline voter removal to commit. The trace showed the surviving configuration remained at the stable predecessor. Test change ccb4760 now permits re-proposal only from a stable one-slot predecessor with no pending log or joint transition, and still requires all expected peers to converge to the final configuration. No claim of conclusively diagnosed transport failure. Physical multi-host Raft deployment remains untested.

Implemented canonical manifest decoding (1f1e423), trusted-local stable applied voter checkpoint export (ded9574), exact-checkpoint manifest construction and matching active voter endorsement helpers (81b3aff, 2e77596). Export contains sensitive application history; 1 MiB snapshot and 4 MiB bridge limits; no public export/signing endpoint or automatic recovery authority issuance. Native/Wasmer regression checks identical independent voter exports (bce98d3).

Implemented explicit offline inspection of existing slot lease and independent records, durable random nonce with fsynced single-use consumption bound to manifest digest (f4180f5, 3bf75b1, 09bbb96, 310c2f2). Inspection cannot boot or change hard/security floors. Canonical epoch/config/commit/term/vote checks and issue/expiration clock checks included. Normal missing-database resume remains forbidden.

Implemented non-voting compacted journal serializer preserving the same-term independent vote and rejecting regressing commit/term, invalid configuration or voter target (fd7eb02, 4fa79cc). Implemented signed checkpoint validation and actual SQLite staging transaction using existing application snapshot installer (2e95a31, d7c993b, f48aedc). Requires externally trusted authority, majority matching active voter signatures, immutable genesis history extension, local replacement certificate/private key and CA validation. Installs temporal history plus manifest/snapshot/journal into empty isolated staging DB with distinct application ID 1380205110. No live token, native state or transport manifest; normal runtime rejects staging artifact. Dedicated staging transaction test and focused sanitizer tests passed in CI 48377028312; full native/pipe/Wasmer jobs and latest nonce hardening verification pending. Security/recovery docs updated.

Remaining Batch B: connect independent authority provisioning, previous credential trust, nonce and staging to offline publication under exclusive slot lease; advance independent records and install exact live binding/journal crash-safely, restrict initial non-voting catch-up and test real same-slot disk loss/replay/interrupted publication. General enrollment of unconfigured slots remains incomplete. No live lost-disk recovery CLI, arbitrary enrollment or automatic authority signing enabled. Batch C and R4c remain planned.

#### Batch B — first same-slot lost-disk recovery through offline publication

Verified baseline: run 48377028312 passed all native/pipe, actual Wasmer and cross-namespace jobs; recovery staging and checkpoint exports verified. Core 48378743971 passed.

Implemented offline publication (ac67251, 5d9c750, d33f2b7, b2da08c): explicit native executable recovery-challenge and recovery-import commands for either native or Wasmer target; independently retained original slot lease, absent database/sidecars, external trusted authority and majority voter endorsement verification, exact checkpoint and replacement key validation, private same-directory SQLite scratch construction with target-specific transport binding and original token. Scratch is fsynced, nonce durably consumed and independent floors advanced before Linux renameat2 RENAME_NOREPLACE and directory fsync. No network starts or voter admission occurs during import. A live enrolled DB is never overwritten. Normal startup still rejects unverified missing-disk initialization. First recovery only: independent floor currently lacks active certificate fingerprint; accept only last-observed genesis epoch 1. Interrupted publication is fail-closed, not automatically resumable; use a distinct spare rather than rolling back records or manually publishing scratch.

End-to-end integration (77d07ec, c36991a): remove an actual enrolled database, retain independent identity records, remove voter through joint consensus, stage/activate fresh key, issue challenge, sign matching committed checkpoint, reject insufficient endorsements and wrong key, import, reject old backup, start as non-voter, catch up, explicitly promote and restart. Full experimental CI 48378790180 passed native, pipe-host, actual Wasmer and network namespace jobs. This verifies the initial importer in the tested environment, not repeated recovery or arbitrary enrollment.

Additional increment (a3d8811, 48e2e51, cf7bf21, 7032301, f335640): process-exit regression after nonce/floor publication and before DB publication; offline manifest and matching-voter endorsement commands; integration now exercises those commands and rejects replay when the recovered DB is absent again. Latest experimental CI 48379400456 and Core CI 48379400375 pending. Authority signing remains an external trusted operator step; no automatic CA or authority issuance. Documentation 94815bf and effb20e describes CLI and publication limitations.

Batch B remains partial: first same-slot disk-loss workflow verified, but repeat recovery needs a separately persisted active credential binding, crash recovery at every filesystem boundary and a safe resumption protocol; arbitrary unconfigured enrollment, actual physical multi-host Raft deployment and general distributed fencing remain incomplete. No simultaneous rollback/Byzantine or copied-key guarantees. Batch C and R4c remain planned.

#### Batch B — repeated recovery and exact-file interrupted publication continuation

Verified baseline: experimental run 48379400456 and Core 48379400375 passed, including offline manifest/endorsement commands and replay rejection.

Implemented independent active certificate/public-key map alongside epochs (eae9ece, c1e99ae, b1b2f54, bb3db35, 1f5ac1b): same-epoch changes or downgrade to epochs-only floor denied, staged local transport override never persisted as committed. Offline importer uses the actual previous committed credential and checks independently observed history against the checkpoint. Legacy epochs-only floors can be extended only while all observed epochs are 0/1; previously rotated legacy floors fail closed and need explicit migration, not deleting records. Two consecutive same-slot lost-disk recoveries, each with a fresh certificate/key, tested in bd4e9f3; full experimental run 48380791752 passed native, pipe-host, actual Wasmer and network namespace jobs.

Implemented pending-publication fence and explicit recovery-resume command (643e581, b90d8b2, 9e0117b): token-bound fsynced pending record binds exact closed SQLite file SHA-256, canonical signed manifest, original destination and intended floors before nonce consumption. Normal startup refuses pending publication. Continuation under original exclusive lease accepts exactly one matching private scratch/destination file, verifies authorization lifetime, idempotently advances same floors, completes no-replace rename and fsyncs before clearing pending marker. No new authorization is granted. Expired, missing, ambiguous or changed files remain fail-closed; no automatic re-attestation or repair. The external authority must ensure the target remains excluded throughout publication.

CI-only fault injection hooks (6710eec, ad52d7e) and integration tests (6465bd3, 23b3df4) interrupt after pending marker, after floor fsync and after rename, deny startup, reject file tampering and resume the exact authorized operation. Focused floor and pending guard tests a40843a. Latest experimental CI 48381418501 pending full verification; earlier 48381207769 still running when recorded, network job passed. Core 48381207915 cancelled by subsequent changes; no new full core success claimed after current changes. Docs 7555575 and 1dc30df.

Verification update: [experimental run 48381418501](https://github.com/sjefvanleeuwen/wasm-db-cluster/actions/runs/48381418501) passed on a40843a, including native, pipe-host, actual Wasmer and network namespace jobs. [Core run 48381306041](https://github.com/sjefvanleeuwen/wasm-db-cluster/actions/runs/48381306041) passed on 23b3df4, which includes the interrupted-publication integration changes.

Identity administration now validates slot numbers, canonical unsigned epoch strings and explicit proof actions before recording an authorization intent. Native TLS process tests cover malformed requests alongside valid staging, cancellation and membership transitions.

Batch B adds opt-in enrollment for slots declared empty in the immutable genesis. A security administrator commits the candidate's unique CA-issued credential after proof of possession. An external authority and a majority of the current voters attest the checkpoint used for offline first provisioning. The new host resumes as a restricted learner, then catches up and can be promoted through the authenticated membership API. Native, pipe-host and actual Wasmer integration gates cover enrollment, interrupted publication, replay, catch-up and promotion. See [RECOVERY.md](RECOVERY.md#first-enrollment-of-an-unconfigured-slot-experimental).

The experimental identity workflow runs full native Raft failover, minority denial and snapshot catch-up over mTLS across three Linux network namespaces. The hosted runner gives each node its own network stack and DNS names. The recovery renewal change passed Core on retry, WASI, native/pipe-host identity, actual Wasmer and network-namespace jobs ([PR #7](https://github.com/sjefvanleeuwen/wasm-db-cluster/pull/7)). Expired pending publications require fresh quorum and independent authority approval for the exact verified file and checkpoint. Opt-in floor mirroring lets the native host and Wasmer sidecar restore each missing floor from a surviving copy during startup or signed offline recovery. Recovery after loss of all copies of either floor still requires retiring the identity and using a distinct pre-pinned spare. The slot binding and pending-publication requirements continue to apply. Batch C is complete for the authenticated membership/identity status API, cross-runtime CI evidence and reconciled recovery documentation. Physical multi-host and power-loss validation remain open. R4c remains planned.

## Phase 4 — C++ analytical execution

The explicit `columnarGroup` plan operator runs snapshot groups in fixed-size typed batches and interval groups using typed columns and the existing interval sweep. It reads the requested data revision and valid time through the existing scan path, after current authorization for authenticated queries. The operator streams eligible inputs and bounds the input rows, group count and group-key memory. Native tests compare aggregate values with the row engine and run a 12,000-row scan. HTTPS tests check tenant and field authorization. Browser and Wasmer tests exercise the shared C++ plan entry points.

The `window` operator supports partitioned ranking and aggregate frames over authorized snapshot rows. It supports explicit ROWS, GROUPS and RANGE bounds with the original running frame as the default. Tests compare frames with SQLite and cover tied ranks, null ordering, empty frames, historical snapshots and tenant/column enforcement.

Reproduce the native aggregation comparison with `python3 analytics-benchmark.py core-dist/raftdb-local`. Each timed query runs in a separate process, and the benchmark checks result parity before reporting latency percentiles, CPU time and peak RSS. The first 30-round comparison used an AMD EPYC 9V74 Linux x86-64 host and a GCC 14.2 `-O1` build.

| Synthetic workload | Columnar median | Comparison median |
|---|---:|---:|
| 8,192 rows, snapshot | 20.14 ms | 25.72 ms, in-memory row engine |
| 8,192 rows, interval | 22.86 ms | 27.84 ms, in-memory row engine |
| 32,768 rows, snapshot | 71.75 ms | 214.31 ms, SQLite spill engine |
| 32,768 rows, interval | 78.63 ms | 402.11 ms, SQLite spill engine |

The standalone trusted operator supports persistent snapshot and interval materialized views with explicit revision reads and atomic, monotonic refresh. Tests use separate processes to exercise refresh, stale revision rejection, conflicting definitions and removal. The SQLite/Raft store remains the source of temporal data.

Authenticated materialized snapshot and interval queries use replicated view definitions and a bounded leader-local cache. Each read obtains a fresh quorum fence and scopes reuse to the explicit data revision, valid-time coordinates and the caller's current identity and rules. Interval queries require one definition covering the requested interval. Tests cover tenant isolation, permission revocation, scheduled policy changes and recomputation after leader failover.

The shared profiling fixture compares row and columnar aggregation of 768 temporal records over 32 groups. It checks result parity before recording timings and reports p50, p95 and p99 for snapshot and interval queries. The Core workflow profiles standalone native processes and HTTPS queries against a three-process native Raft cluster. The WASI workflow profiles standalone Wasmer processes. The frontend workflow times the same authorized queries inside Chromium's unified runtime. Each run uses two warm-ups and 21 measured samples per variant and mode, alternating plan order. Standalone timings include process startup. Distributed HTTPS timings include authentication, transport and a Raft read fence. Browser timings include the in-browser read fence. The numbers characterize the CI fixture and its execution paths.

Run the shared profile with `python3 analytics_profile.py core-dist/raftdb-local` or `python3 analytics_profile.py --runtime wasmer ./wasmer-local.sh`. The distributed fixture uses `python3 native-client-tests.py core-dist/raftdb-raft-local --profile-analytics`. Set `RAFTDB_PROFILE_ANALYTICS=1` for the unified browser integration test.

Phase 4 analytical acceptance gates are verified before ontology and higher-level bindings. Keep the ontology work in PR #3. Sentrilis owns the ontology model lifecycle.
