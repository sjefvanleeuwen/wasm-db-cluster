# RaftDB — unified C++ temporal database

[Live dashboard](https://sjefvanleeuwen.github.io/wasm-db-cluster/)

The default dashboard runs three independent unified C++/SQLite WebAssembly replicas, each with its own Raft, transaction, authorization and query engine. Native and WASI/Wasmer targets share that C++ source. JavaScript is limited to browser host integration and UI on the default page. The old split-module engine lives under `reference/` for differential tests and legacy server compatibility.

## Independent pipelines

- **RaftDB Core CI**: changes to consensus, transport, state machine, database adapters, core tests, or core dependencies trigger the core workflow. Builds C++ WASM, runs all 186 tests with native SQLite and all 186 with SQL.js WASM, then publishes a versioned core artifact and exact-content cache.
- **RaftDB Frontend CI and Pages**: changes under `frontend/` trigger UI CI, not core CI. The dashboard consumes the exact content-hashed tested core assets from the cache. It packages the page and tests startup, local WASM assets, three replica views, data replication and partition recovery in Chromium. It publishes only after tests pass.
- A successful main-branch core run also triggers frontend integration and deployment, including all 186 in-browser tests.
- On a cache miss (first build, eviction, or changed core source), the frontend workflow builds and runs both core suites before saving and using the assets. No stale-key fallback. This can duplicate work if core and frontend workflows start simultaneously, but it never publishes untested core binaries.
- Pull requests test without deploying. Both workflows can be dispatched manually. The runner is pinned to Ubuntu 24.04 for Chromium compatibility.

## Source boundaries

| Area | Source |
|---|---|
| Raft consensus | `raft-node.cpp` |
| Browser host adapter | `frontend/unified-host.js` |
| Replicated state machine | `state-machine.cpp`, `native-runtime.cpp`, `native-raft-runtime.cpp` |
| Query and SQL engine | `native-query.h`, `native-select.h`, `native-sql.h` |
| Reference JS engine | `reference/` (maintenance only) |
| Core tests | `tests.js`, `db-tests.js`, `provider-tests.js` |
| Dashboard and browser tests | `frontend/` |
| Core artifact | `core-dist/` (generated) |
| Published website | `dist/` (generated) |

## Local development

Requires Node.js 22.16+ for build/test tooling, Clang, LLD, Python 3, Emscripten 4.0.15 and an extracted SQLite source tree for the unified browser build. Set `SQLITE_SOURCE` to that tree and activate Emscripten before the commands below. Native executables do not require Node.js at runtime.

```bash
npm install
npm --prefix frontend install
npm run build:core
npm run test:native
npm test
npm run build:frontend
python3 -m http.server 8080 --directory dist
```

Open http://localhost:8080 for the unified C++ engine; `reference.html` is the legacy test dashboard. Run `npm run build:frontend` to package both. `npm run build:reference` packages just the reference page, without replacing the default index. To intentionally use the old reference engine as the default in a legacy-only local build, set `RAFTDB_REFERENCE_AS_DEFAULT=1` when running `npm run build:reference`. To run browser tests, install Chromium with `npm --prefix frontend exec -- playwright install --with-deps chromium`, then use `npm run test:browser` with the server running. Set `RAFTDB_FULL_BROWSER_TESTS=1` to additionally run the 186 core tests in Chromium. `npm run build` builds both core and frontend.

The SQL.js dependency is vendored for the reference dashboard only; the unified default links SQLite directly and never loads SQL.js. The optional official SQLite provider requires a compatible distribution under `dist/vendor/official/` or network access to its CDN. Its actual WASM integration has not been verified. Provider selection is at initialization, not live migration.

## Contract and limitations

`DatabaseProvider` has `name` and `create(nodeId)`, returning a synchronous `DatabaseConnection`: `exec(sql)`, `run(sql,...params)`, `all(sql,...params)`, `export(): Uint8Array`, `close()`. Initialization happens outside the provider. The adapters never see Raft RPCs. The state machine applies deterministic inventory commands only after quorum commit, with audit/deduplication. Local replica reads may be stale.

Three logical databases share the loaded SQLite WASM engine instance in the browser, but not database contents. Each Raft node has its own WASM instance/memory. Native provider creates separate temporary SQLite files and removes them on close; crash/recovery in the lab preserves process memory. Raft v2 adds optional durable storage and automatic compaction with snapshot installation. Managed SQL tables support automatically versioned DDL and DML; arbitrary SQLite SQL, linearizable reads, and live provider migration remain outside the API. The retained suffix is bounded to 256 entries; snapshots retain full temporal history and have a 16 MiB limit. A native production adapter requires persistence, error recovery and a real network host. GitHub Pages serves a client-side simulation, not a hosted persistent database service.


## Bitemporal layer
See [TEMPORAL.md](TEMPORAL.md). Normal inventory writes are automatically versioned, and generic temporal relations support atomic interval changes. The dashboard includes time travel queries and a retroactive correction demo. The provider and C++ Raft protocol are unchanged.


## Recovery and clocks
See [RECOVERY.md](RECOVERY.md).

## Temporal SQL
See [TEMPORAL-SQL.md](TEMPORAL-SQL.md). The dashboard now includes managed SQL tables, SQL historical snapshots, and opt-in browser persistence. Native filesystem persistence is tested using separate OS processes.


## Security and temporal algebra
See [ROADMAP.md](ROADMAP.md), [SECURITY.md](SECURITY.md) and [ALGEBRA.md](ALGEBRA.md). A trusted-host gateway uses current replicated policies, quorum fences, tenant filtering and column permissions before temporal algebra execution. Raw dashboard/SQL/operator methods remain privileged lab interfaces, not secured APIs.


Phase 2/3 extensions: secure SQL read snapshots, permission-gated JSON export, temporal foreign key constraints, temporal outer/anti joins, native JWT authentication, durable audit, HTTPS gateway and mutual TLS peer transport. See SECURITY.md and ALGEBRA.md. The native security tests exercise real local TLS sockets, independently of the browser pipeline.


The next phase 2/3 increment adds AES-256-GCM Raft persistence, an independent native SQL.js node host with mTLS, temporal uniqueness, interval intersection/semi-joins and per-query scan reuse. The native process integration is tested separately from browser CI. See SECURITY.md and ALGEBRA.md.


The native async gateway adds JWT HTTPS access to individual native database nodes, quorum-backed reads and replicated mutation idempotency keys. Indexed temporal entity scans and bounded cursor pipelines support secured scan/filter/project/limit. See SECURITY.md and ALGEBRA.md for limitations.


Phase 2/3 increment: a native failover client, local principal quotas, a reloadable mounted key-ring adapter, current/historical scan predicates, bounded streaming inner joins under LIMIT, and a restricted parameterized SELECT-to-algebra compiler. See SECURITY.md and ALGEBRA.md.


Phase 3: adaptive multi-relation join planning, active-interval aggregation, grouped/ordered SELECT and temporal DISTINCT. Phase 2 is parked; security regression tests remain mandatory. See ALGEBRA.md and ROADMAP.md.


Phase 3 adds optional encrypted external merge sort and partitioned temporal joins for native hosts. See ALGEBRA.md for configuration, bounded-memory guarantees and limitations.

Phase 3 adds typed scalar attribute indexes and bounded temporal delete cascades. See ALGEBRA.md.

Phase 3 adds external grouping, sample-based bounded join-order DP, and reproducible native spill benchmarks (`node phase3-benchmark.js`).


C++ migration M1: materialized scalar filter, numeric aggregation, stable sort and hash join hot loops execute in `query-kernel.wasm`. The C++ source also builds a native kernel test executable. See MIGRATION.md for the precise remaining JavaScript surface and migration plan.

M2 increment: C++ ABI v2 adds compound three-valued predicates, temporal coalescing, coverage joins, set operations and breadth-first graph traversal. See MIGRATION.md.

M2 ABI v3: resumable C++ streaming hash probes, external sort run and partition probe kernels, equality frequency estimation and connected subset DP planning. See MIGRATION.md.

M2 ABI v4: C++ interval event sweep, multi-measure aggregation and isolated external snapshot accumulators. See MIGRATION.md.

M3 initial: C++ policy-rule matching, allow/deny masks and temporal interval surgery, retaining reference differential tests. See MIGRATION.md.

M3 ABI v6 adds C++ temporal integrity checks and cascade gap calculation. The separate `state-machine.wasm` executes temporal version replacement through SQLite host bindings; the same source has a native SQLite C API integration test. See MIGRATION.md.

M3 state ABI v2: C++ controls replicated transaction, idempotency replay, integrity savepoint/rollback and receipt ordering; inventory arithmetic also runs in C++. See MIGRATION.md.

M3 state ABI v3: bounded C++ JSON envelope decoder, security dispatch and preflight, and temporal batch iteration. See MIGRATION.md.

M3 state ABI v4: C++ typed structural command checks, recursive cascade control and managed-SQL sequencing. See MIGRATION.md.


### Standalone native local runtime (M4 initial)

See [Preview packages](PREVIEW.md) for the Linux native and Wasmer archives, a bitemporal quickstart, and local package verification.

Build independently of Node.js with a C++17 compiler and SQLite development headers:

```sh
c++ -O2 -std=c++17 native-runtime.cpp query-kernel.cpp -lsqlite3 -o raftdb-local
./raftdb-local local.sqlite init
./raftdb-local local.sqlite set 1 1000 products A 0 null '{"price":100}'
./raftdb-local local.sqlite set 2 1100 products A 100 200 '{"price":85}'
./raftdb-local local.sqlite get products A 1 150
./raftdb-local local.sqlite get products A 2 150
./raftdb-local local.sqlite history products A
python3 native-runtime-tests.py ./raftdb-local
```

Local-only trusted operator CLI; separate plaintext SQLite format, no distributed or secured API compatibility yet. Do not open an existing cluster database with this executable. See MIGRATION.md.


### Native Raft loopback lab

```sh
c++ -O2 -std=c++17 native-raft-runtime.cpp raft-node.cpp query-kernel.cpp -pthread -lsqlite3 -lssl -lcrypto -o raftdb-raft-local
python3 native-raft-tests.py ./raftdb-raft-local ./raftdb-local
```

One native process per replica, trusted localhost UDP, persistent Raft log and SQLite application receipts. The stdin operator protocol supports status, submit, receipt and explicit-revision get. No authenticated network service or full domain/query parity yet. Native snapshots and compaction are verified. Do not expose this lab to untrusted clients. Browser WASM remains a required deployment target.

Native snapshot extension: `compact` in the operator protocol requests log compaction. `status` reports `base` and `snapshotBytes`. The native Raft host stages and atomically installs full historical snapshots with their Raft journal, within the 16 MiB transfer bound. See MIGRATION.md.


Native mutual TLS lab mode (OpenSSL development headers required):

```sh
./raftdb-raft-local node0.sqlite 0 3 12000 --tls ca.pem node0.pem node0.key ./pins
python3 native-raft-tests.py ./raftdb-raft-local ./raftdb-local --tls
```

The pin directory must contain node0.pem through nodeN.pem (one distinct certificate for each configured node); peers use TLS 1.3 and the exact configured certificate. TLS transport remains loopback-only and separate from UDP mode. A persisted transport manifest rejects mode/pin changes. Application data is still plaintext SQLite. Native TLS CI passed (run 48232203333). Native database encryption at rest is NOT IMPLEMENTED and deferred due to anticipated performance overhead of full-image encryption per commit. Existing encrypted JS-hosted storage is unchanged. Use appropriate encrypted storage infrastructure before storing sensitive production data; TLS protects data in transit, not at rest. See ROADMAP.md.

Native materialized algebra (requires nlohmann-json3-dev): `raftdb-local DB query REV FROM TO PLAN_JSON` or `raftdb-local DB snapshot REV VALID_AT PLAN_JSON`. The native Raft operator protocol supports the same explicit-revision query/snapshot commands. Plans use the existing temporal algebra AST. Native `apply ID COMMAND_JSON` supports bounded atomic temporal batches. Trusted operator use only; full cross-target parity and authorization gateway are not yet verified.

Native domain bindings: `apply` accepts temporal security metadata, secured writes and unique/FK constraints, including recursive delete cascades. `secure-snapshot`/`secure-query` apply current policy masks before native algebra, for trusted operator diagnostics only (actor selection is not authentication). Untrusted clients must not access the operator interface. Managed SQL and authenticated gateway parity are pending. See MIGRATION.md.

Native managed SQL: `raftdb-local DB sql-query REV AT SQL PARAMS_JSON` and `raftdb-local DB sql-plan REV FROM TO RECORDED SQL PARAMS_JSON`. The planner emits a deterministic schema/patch command for `apply` or trusted Raft submit. Native SQL boundary validation runs through the shared state machine. Operator-only; CI pending.

Standalone WASI build: set `WASI_SDK_PATH` to wasi-sdk 34+, `SQLITE_SOURCE` to the official extracted SQLite source, and run `bash build-wasi.sh`. With Wasmer 7.5 and Cranelift, `bash wasmer-local.sh /absolute/path/db.sqlite init` uses a restricted directory mount. Dedicated WASI CI executes the native local, algebra, domain and SQL test suites; initial verification pending. Distributed WASI/TLS is not yet available.

Native HTTPS candidate (loopback only): append `--api PORT CERT KEY JWT_PUBLIC_KEY ISSUER AUDIENCE KID` to the native Raft `--tls` invocation. `POST /v1/execute` with a Bearer RS256 token and JSON `op: query|export|secWrite|secIdentity|secPolicy|secConstraint`. Reads commit a fresh security fence; writes require `ik`. Actor is derived from the verified token. Bootstrap remains a trusted operator operation. Native at-rest encryption is not implemented. See MIGRATION.md for limitations.

Trusted native local operators can opt into bounded temporary SQLite external execution with `spill-snapshot REV AT PLAN` or `spill-query REV FROM TO PLAN`. The scratch store is plaintext and not exposed through secured APIs. Single interval groups remain bounded. Use only in a controlled environment.

Native external grouping supports disk-backed interval events with bounded active overlap, and external join graphs use the C++ bounded DP optimizer. Trusted operator-only scratch execution; no at-rest encryption. CI pending.

Distributed Wasmer target: build with `build-wasi.sh`, compile `native-wasi-sidecar.cpp` with `-std=c++17 -pthread -lssl -lcrypto`, set `RAFTDB_WASI_GUEST` to the absolute `wasmer-raft-guest.sh` path, then run `raftdb-wasi-sidecar DB ID PEERS BASE_PORT --tls CA CERT KEY PIN_DIRECTORY`. C++ guest executes Raft/SQLite; native sidecar owns mTLS. Trusted operator-only, loopback peers; no guest HTTPS endpoint. Verification pending.

Native parameterized SELECT: `raftdb-local DB compile-select SQL PARAMS_JSON`, `raftdb-local DB select REV FROM TO SQL PARAMS_JSON`, `raftdb-local DB select-snapshot REV AT SQL PARAMS_JSON`, and trusted `secure-select ACTOR REV FROM TO SQL PARAMS_JSON`. The native HTTPS query/export body may use `select` and `params` instead of `plan`; the result is still subject to current policy and quorum fencing. Restricted compiler, not arbitrary SQL. CI pending.

The distributed Wasmer sidecar now accepts the same optional `--api PORT CERT KEY JWT_PUBLIC_KEY ISSUER AUDIENCE KID` arguments as the native host. Authentication occurs in the C++ sidecar; authorization, fresh fences and queries execute in the WASM guest. Initial CI pending.

Unified browser preview: `unified.html` (Emscripten, one C++/SQLite WASM module per replica), linked from the reference dashboard. The C++ engine includes Raft, algebra, SELECT compilation and policies; JS is the browser transport/clock/IndexedDB adapter. Explicit local checkpoints only. Initial browser CI pending; the reference dashboard remains the default until acceptance.

The unified browser build promotes the C++ engine to `index.html`; `reference.html` retains the separate-module dashboard for comparison. Browser integration passed in run 48284679658. A shared 100-assertion browser differential gate is added; latest promotion CI pending.

The default home page preserves the original RaftDB dashboard layout and controls while using the unified C++ engine. It exposes real Raft events, log/replica statistics, network faults, inventory transactions, temporal SQL, time travel, policy demonstrations and named IndexedDB checkpoints. `unified.html` is the compact console; `reference.html` retains the 186-test legacy dashboard. The restored home page runs fresh unified-engine smoke checks, not the legacy 186 tests, and CI runs the full suites separately. Named browser storage is periodically checkpointed and flushed on explicit restart, not guaranteed durable at every commit. Legacy namespaces are separate.

### Dynamic browser Raft membership

The restored dashboard now has **+ Add node** and **Remove node** controls. The browser build supports 3–7 voters and stable node identities. New nodes catch up as learners before C++ joint consensus promotes them; the final configuration is persisted in the log and compacted snapshots. Remove an online follower (minimum three voters); the serving leader cannot be removed directly in this version. Native and Wasmer remain fixed membership pending authenticated peer provisioning. Browser checkpoints retain membership and retired journals. CI pending; see ROADMAP.md R1–R4.

### R3 — Interrupted membership recovery

R1/R2 verified: core 48289964794, browser 48290306405, Wasmer 48290306720. Added durable host intent, Resume membership change UI, v3 IndexedDB checkpoints with v1/v2 compatibility, learner and retired-node guards, outgoing-leader final commit before stepdown, native C++ membership kernel checks and browser interrupted joint/final failover and restart tests. Native/Wasmer deployed configurations remain fixed; expanded CI pending.

### Opt-in dynamic native and Wasmer deployments (R4a)

Build `core-dist/raftdb-raft-dynamic` or `wasi-dist/raftdb-wasi-dynamic-sidecar` (with the matching dynamic guest). Use `DB NODE_ID INITIAL_VOTERS BASE_PORT --tls CA CERT KEY PIN_DIRECTORY` and optionally the existing `--api` arguments. The directory must contain seven distinct `node0.pem`…`node6.pem` certificates, including slots not yet running. Start the initial 3–7 contiguous voters; start additional slots using the same initial voter count and pin manifest. `membership` returns committed/latest masks and per-slot match indexes. `membership-propose 15` on a stable three-voter leader adds slot 3; wait for its log catch-up and final committed mask before proceeding. Remove only an online caught-up follower and stop it after it has applied its removal; retain its database for rejoin. Membership commands use trusted stdin, not HTTPS. Dynamic and fixed databases are incompatible by design; no silent conversion. A lost voter database must not be recreated under an existing identity. Fresh clusters only, unique certificates, loopback transport. R4a verified (core 48298813782; Pages 48299209834; Wasmer 48299209850). Runtime certificate changes and remote provisioning are not implemented.

### Required local identity registry for dynamic hosts (R4b.1)

Create a private persistent directory (chmod 700) outside the database volume, shared by the slots of this local cluster. Set `RAFTDB_IDENTITY_DIR=/absolute/path/to/identity-registry` for every dynamic native/Wasmer invocation. Only for the first start of an unused slot with no database, set `RAFTDB_IDENTITY_MODE=new`. Subsequent starts use the default `resume` (unset the variable or set it to resume). For a planned one-time upgrade of an intact R4a journal, use `adopt` instead of new; do not adopt backups or lost-disk replacements. Keep the same registry, canonical DB path, initial voter count, port and pins. Registry files are private and durable; a slot lease prevents duplicate processes on this host. Existing token, journal and identity binding must all match before voting. Do not delete or regenerate registry records to bypass a failure. The Wasmer dynamic launcher now receives the mode and token from its sidecar, not directly from an operator. This is not a distributed epoch fence and does not detect stale backups or stolen certificates. CI pending.

### Read-only cluster identity dashboard (R4b.3)

For the experimental native gateway or Wasmer sidecar, open `/identity` on the current leader's loopback HTTPS API port. Use the hostname on the gateway certificate and a browser that trusts its issuer. Enter a `security-admin` Bearer token to read committed membership, credential epochs, active and staged fingerprints, and transport policy. The page clears the token field after submission and requests a fresh authorized snapshot each time. The dedicated `GET /v1/membership` endpoint uses the same quorum and authorization checks as `membershipStatus`. See [RECOVERY.md](RECOVERY.md) for enrollment, rotation, and recovery procedures.

### Authenticated dynamic membership administration (R4b.2)

On an opt-in dynamic host with the existing HTTPS API configured, send `{"op":"membershipStatus"}` to `POST /v1/execute` with a JWT for a current `security-admin`. To add slot 3 from a three-voter configuration, send `{"op":"membershipPropose","targetMask":15,"expectedMask":7,"expectedConfigIndex":0}` (use the actual index returned by status). The learner must already be running. A 202 response includes `proposalIndex`, `authorizationRevision`, and `committed:false`; poll authorized membership status until the final configuration commits. On 409, obtain a fresh configuration and reassess; never blindly resubmit. Ordinary or revoked identities receive 403, invalid tokens 401, and unavailable quorum 503. The local operator stdin remains trusted. Fresh fence intent is durable; the response is not a membership completion receipt. Fixed membership hosts do not enable these operations. CI pending.
