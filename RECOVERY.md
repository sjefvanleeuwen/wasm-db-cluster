# Raft v2: recovery, compaction and logical time

The C++ ABI now persists before votes, appended entries, commit advances and successful snapshot acknowledgments. The host storage contract is synchronous load/save/clear, with an atomic envelope containing the compacted application snapshot plus the current Raft state. Restart creates a new WASM instance, restores term/vote/absolute log indexes, loads the application snapshot and replays only the committed suffix. A persisted uncommitted suffix is not applied. The durable format is v2; v1 did not have persistent records.

MemoryRaftStorage is for deterministic tests; BrowserRaftStorage uses localStorage and checksums, with browser quota and durability limits. FileRaftStorage uses same-directory atomic rename plus file/directory fsync on a local filesystem. Each node ID must have a single exclusive writer; process locking and deployment orchestration are not provided. The dashboard defaults to ephemeral storage and provides an explicit named durable cluster open/resume control. Destructive reset and partition demo are disabled in durable mode.

```javascript
const storage = new MemoryRaftStorage();
const x = new DatabaseCluster(wasm, provider, 42, Date.now, {storage});
x.step(2500);
// submit and commit data
x.restart(1); // new WASM instance and replay
x.close();
const y = new DatabaseCluster(wasm, provider, 42, Date.now, {storage,resume:true});
```

Use FileRaftStorage in a Node host to persist across process exits. For a new cluster, choose a fresh directory; reset is destructive. Resume requires all configured node records in this lab harness. A real network host can restore one independent RaftNode instead.

## Compaction

The Raft log uses absolute indexes and a 256-entry retained suffix, not a 256-transaction lifetime limit. At 128 applied entries, or on explicit compact_log(), a node creates a host snapshot of committed state, persists the new base index/term and removes the prefix from the retained log. InstallSnapshot RPCs stream 512-byte chunks with offset acknowledgments, retransmission and term checks. A lagging follower installs the snapshot, retains a matching suffix where possible, then resumes AppendEntries. Temporal versions, audit, deduplication and transaction timestamps are preserved; compaction is of Raft metadata, not temporal facts. The snapshot has a 16 MiB maximum; large databases need streaming SQLite page checkpoints and a retention strategy. A full history snapshot grows with retained history. A production transport needs authentication, backpressure, integrity protection and resource limits.

## Hybrid logical clock

Each committed transaction has a physical UTC label and logical tie-breaker. Clock regressions cannot move recorded knowledge backwards. HybridLogicalClock provides local tick/observe with a configurable remote future-drift bound; application commits merge replicated proposals with prior committed labels without reading any local clock. The authoritative transaction order is still the Raft index. UTC labels are not exact physical commit times. Production deployments still need synchronized, monitored time sources, clock health policies and authenticated peers.

## Verification scope

Nine new recovery/clock cases run on both providers and in the browser. The Node filesystem adapter is tested in CI across separate child processes. Browser CI checks localStorage recovery after page reload. This remains a lab, not a formally verified production distributed database. Persistence/storage failures fail-stop the affected node; operator recovery is required. No online upgrade from old wire versions, dynamic membership or linearizable reads.
