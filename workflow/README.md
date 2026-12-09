# RaftDB workflow engine — parallel track W

This module is independent of database migration track M. It uses portable C++17 with no third-party dependencies. The database never depends on the workflow engine.

| Milestone | Scope | Status |
|---|---|---|
| W1 | Deterministic version-pinned state machine, start/signal, optimistic revision, command deduplication, independent tests | Implemented; verification pending |
| W2 | Native temporal store adapter, replicated atomic transitions, historical valid/transaction-time queries | Planned |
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
