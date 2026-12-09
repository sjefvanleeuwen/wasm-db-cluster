# RaftDB development roadmap

Security-first, provider-neutral, temporal-by-default architecture. Keep core and frontend CI independent. Every feature requires tests; do not promote a build with failing checks.

| Phase | Deliverable | Status |
|---|---|---|
| 1 | Stabilize Raft, SQLite, persistence, snapshots and temporal SQL; verify native, WASM and browser pipelines | Core, cross-process persistence and browser deployment passed (150 tests/provider) |
| 2 | Identity provider, RBAC, ABAC, row/column and tenant policies, temporal grants, audit, secure execution boundary; authenticated transport and production host | PARKED — functional baseline accepted for continued development; 123 tests/provider and native security integration passed. Maintenance and regression fixes only; production hardening deferred |
| 3 | Language-neutral temporal relational algebra: selection, projection, interval joins, union/difference, grouping, graph traversal, integrity, planner | PARKED — functional baseline accepted; 150 tests/provider and native external-memory tests passed; synthetic benchmarks recorded. Maintenance and regression fixes only |
| M | C++/WASM migration of database runtime; native and portable WASM ABI, differential parity | ACTIVE — M1 verified (157 tests/provider); M2 ABI v3 verified (167 tests/provider); M3 ABI v5 verified (175 tests/provider); State ABI v2 verified (180 tests/provider); state ABI v3 verified (183 tests/provider); ABI v4 verified (186 tests/provider); M4 standalone local native C++/SQLite verified; native three-process loopback Raft host verified; atomic native snapshots, compaction and catch-up verified; native mutual TLS 1.3 peer transport verified (186 tests/provider); native materialized algebra, atomic batches, temporal security policies and integrity/cascade bindings verified; native managed SQL verified; standalone WASI/Wasmer local persistence/algebra/domain/SQL verified; browser Pages verified; native authenticated HTTPS, streaming limits and opt-in native scratch sort/join/group verified; native external event sweep and spill-aware DP join graph verified; distributed WASI guest and native mTLS sidecar verified (48278356832); cross-target command/query differential harness initialization fixed; legacy inventory native integration passed; native SELECT compiler and 200 core differential assertions verified (48281030280); shared native/WASI authenticated client protocol verified; unified Emscripten browser integration verified (48284679658); default unified browser and shared 100-assertion browser differential gate verified (48285720971); JS engine moved into reference/, default build requires unified engine; core reference-isolation CI passed (48286902971); original dashboard restored and verified (48288556328); dynamic browser Raft membership implemented, CI pending | 
| R | Dynamic Raft membership: learners, replicated joint consensus, dynamic dashboard, durable configuration and snapshot recovery | R1/R2 browser membership verified (48290306405); R3 interrupted transition recovery verified (48296378444); R4a pre-pinned native/WASI dynamic deployment verified; R4b.1 local identity registry native verification passed; R4b.2 guarded membership API implemented, CI pending |
| R4c | Distributed Key Vault and Secrets Management: encrypted versioned secrets, cryptographic operations, key providers, temporal authorization and audit | Planned — after R4b.3 distributed identity and transport verification; no vault implemented yet |
| 4 | C++ analytical provider, columnar temporal OLAP, vectorized execution, windows and materialized views | Ready for development after reference-isolation regression gate; not started |
| 5 | Temporal ontology engine, semantic relationships and inference | Planned |
| 6 | Extended GraphQL and Prisma-style typed nested SDK | Planned |
| 7 | Governed AI agents, tool access, decision provenance and temporal context | Planned |
| Optional | SPARQL/RDF interoperability adapter | Planned |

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

Phase 2 and 3 remain frozen for feature expansion; performance work is planned, not started. Security regression checks remain mandatory.


## Migration track M — C++ runtime before analytics

Keep the 150-test/provider JavaScript implementation as a reference. M1: typed portable C++17 kernels for materialized scalar filters, numeric aggregates, stable sorting and temporal hash joins; use them by default in native Node/WASM and browser execution with differential tests. M2: port full relational operators, streaming and external-memory orchestration and query planning. M3: port temporal storage mutation and integrity logic and authorization policy evaluation without weakening the current trust boundary. M4: consolidate SQLite C and C++ engine using portable host interfaces; native executable and WASI/Wasmer integration tests. JavaScript should ultimately be frontend/host/SDK glue, not the database computation runtime. No phase 4 implementation until migration checkpoint. Existing security tests remain mandatory. Native C++ kernels and WASM share the same source; a standalone local C++ executable is verified; the native loopback Raft host is verified; its snapshot extension is under verification; full secured distributed native database and Wasmer runtime are not yet available.


### Required portable targets

Preserve browser WebAssembly execution and the separate frontend/Pages regression pipeline throughout migration. Native C++ and WASI/Wasmer are additional deployment targets, not replacements. Use the same portable C++ engine source and replaceable filesystem, networking, clock and crypto adapters. Browser-host JS may remain for browser API integration; do not treat a browser owned by an untrusted user as a production security boundary. Do not mark migration complete until feature parity is verified across the intended targets.


### Deferred native encryption at rest — NOT IMPLEMENTED

Decision: park database-level encryption for the standalone native C++ runtime. Do not implement the proposed whole-image AES-GCM persistence layer, because serializing and rewriting the complete SQLite image after each durable commit would introduce write amplification, additional memory use and potential latency/throughput regressions. These are architectural performance concerns, not measured benchmark results. Native application SQLite data, Raft journals and snapshots remain plaintext at rest; verified mutual TLS protects peer traffic in transit only. Existing encrypted storage support in the JS-hosted runtime is retained. Before sensitive production deployment, evaluate optional SQLCipher or infrastructure-level encrypted storage and benchmark durability, recovery, latency and throughput. No native encryption-at-rest implementation is claimed or scheduled in the current migration. Continue native query integration, domain/security parity, authenticated client access, WASI/Wasmer and cross-target regression verification; preserve browser support and keep phase 4 deferred until the runtime migration checkpoint.


### JavaScript feature freeze — unified C++ runtime default

The unified Emscripten browser, native executable and WASI/Wasmer runtime share the C++ engine. Browser promotion and the 100-assertion shared browser fixture passed; core 48285378825, Pages 48285720971 and WASI 48285721024 all passed. Move replaced JS computational modules into `reference/`; root compatibility shims are retained for existing tests and the legacy JS server. Keep that server available for its encrypted persistence/spill, audit and quotas; do not silently substitute weaker native equivalents. The default browser must load only the unified engine, not SQL.js or split WASM modules. A legacy-only build requires an explicit option. Do not copy native executables into the public frontend artifact. Future database computation belongs in shared C++ code. Native at-rest encryption remains NOT IMPLEMENTED/deferred. Per-commit browser durability, secured native external-memory execution, remote deployment and production hardening remain explicitly deferred for the functional migration baseline. No performance gain asserted without measurements. Phase 4 is ready for development once this refactor passes the regression gates.


## R — Dynamic Raft membership (requested 2026-12-09)

- R1: shared C++ joint-consensus implementation compiled into the unified browser target, seven addressable slots, three to seven voting members, one change at a time. Joint entries require old and new majorities; final entry follows committed joint configuration. Membership is part of the durable log and snapshots, not a JS-selected quorum.
- R2: browser learners catch up before promotion. Dashboard adds/removes nodes, shows dynamic quorum and membership transition state, and arranges replica cards and network links dynamically. Removed identities retain their journal before rejoin. Online follower removal only; direct serving-leader or offline removal and membership authorization are deferred.
- R3: validate snapshot catch-up, joint majority safety, dynamic elections, removal/rejoin, checkpoint recovery and migration of legacy browser journals; basic browser tests verified (48290306405). Expanded C++ quorum/intersection, legacy journal conversion and interrupted-transition tests added; CI pending. Native and WASI keep their existing fixed-membership transport and format until dynamic peer provisioning and certificate lifecycle are designed and tested. Browser transport remains simulated and local, not a production deployment.
- R4 (planned): dynamic authenticated native/WASI peer discovery and certificate pin manifest transitions; offline/leader removal, bounded learner lifecycle and adversarial partition/restart/property tests. Do not equate this initial browser feature with production reconfiguration. Preserve all prior fixed-cluster regression gates and the phase 4 analytical roadmap.

### R3 — interrupted membership recovery

R1/R2 passed core 48289964794, Pages 48290306405 and WASI 48290306720. Persist the browser's pending add/remove intent separately from the authoritative C++ membership log, provide an explicit Resume membership change control, and retry only against an elected leader and matching configuration. Checkpoint version 3 retains intent; v1/v2 remain readable. An outgoing leader elected during a joint transition may finish replicating the final configuration; it steps down after final commit and cannot accept fresh writes once excluded from its latest configuration. Add native C++ kernel assertions for dual-majority intersection, outgoing-leader finalization, snapshot configuration and v2 journal conversion, plus actual browser partition/restart tests. Expanded gate passed (48296056682, 48296378444, 48296378562), including 1,530,368 quorum intersections. This is not a formal proof of Raft.

### R4a — Pre-authorized authenticated dynamic native/WASI deployments

Separate opt-in dynamic binaries use the shared joint-consensus C++ kernel with seven pre-pinned TLS identities and a persisted initial voter count (3–7). Trusted local operator `membership` and `membership-propose MASK` commands expose progress and propose one change. New processes start as learners outside the initial set; promotion requires matched committed log. The Wasmer sidecar authenticates all slots, while only its guest controls votes and commits. Snapshot membership is validated and persisted in all dynamic hosts. Dynamic transport manifests bind initial voters and pins and cannot reopen fixed journals. Fixed binaries remain unchanged. Actual TLS process tests cover 3→4→5, minority denial, leader failure, removal/rejoin, snapshot/history, restart and bootstrap mismatch. R4a passed core 48298813782, Pages 48299209834 and Wasmer 48299209850. R4b remains planned: authenticated enrollment and certificate rotation/revocation, multi-host discovery, explicit offline/leader removal, distributed lost-disk identity fencing, administrative authorization and production deployment. Never recreate a previously voting identity from an empty database or share a pin/key across clusters. Native encryption at rest remains deferred.

### R4b.1 — Independent local identity registry

Dynamic native and Wasmer hosts now require a private, persistent registry directory separate from the SQLite data volume. A per-slot exclusive lease and fsynced enrollment record bind the absolute database path, runtime, initial voter count, port and seven certificate pins to a random token stored in the Raft database. Default startup is resume only. Explicit new enrollment is permitted only for an absent database and previously unenrolled slot. Explicit adoption is limited to intact R4a journals without an existing binding, not lost-disk recovery. Missing, empty or mismatched journal/token fails before Raft participates. The Wasmer sidecar owns the external registry and the guest validates the token; no database execution in the sidecar. Actual TLS process tests cover duplicate use, loss of a database, forbidden re-enrollment, token mismatch and adoption. CI pending. This is a local administrative guard, not distributed identity epochs, stale-backup fencing, anti-rollback storage or certificate lifecycle. Do not delete the registry, reuse credentials elsewhere, or restore a stale journal. Failed/incomplete enrollment fails closed and requires operator investigation. R4b.2: administrative membership authorization and guarded transition API; R4b.3: distributed identity epochs and certificate enrollment/rotation/revocation, remote discovery and production recovery. Phase 4 analytical work remains separate.

### R4b.2 — Authenticated administrative membership API

R4b.1 native identity and dynamic membership tests passed in core run 48300281256; browser and Wasmer verification still pending at implementation time. The shared dynamic host now accepts `membershipStatus` and `membershipPropose` through the existing authenticated HTTPS execute endpoint. Both require a fresh committed secFence and current security-admin role. Proposals require an expected voter mask and committed configuration index; reject stale requests, competing/pending configuration, outgoing leader removal and intervening log appends after authorization. Wait for a new learner to acknowledge the authorization fence before proposing. HTTP 202 explicitly means accepted but not committed; poll fresh authorized status for final configuration. The replicated security fence records actor and intended target/configuration in the receipt, not a completion receipt. Native and WASI use the same C++ handler; the sidecar still only authenticates and transports. Trusted stdin remains privileged; fixed binaries do not expose this API. Tests cover revoked/ordinary users, expired tokens, stale configuration, accepted proposal, durable intent and minority denial. CI pending. No claim of durable idempotency keys or distributed membership admin audit completion. R4b.3 distributed identity epochs, certificate lifecycle and remote discovery remain planned.


#### R4b.3a–g — Distributed identity and certificate lifecycle acceptance gates

Status: planned; no distributed identity enforcement is enabled by this document.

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
