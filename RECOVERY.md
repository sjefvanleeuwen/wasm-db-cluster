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

## Experimental fixed-pin slot retirement and spare-slot recovery (R4b.3)

The conservative replacement path never reuses a retired voting slot or its key. It is an opt-in experimental capability, not arbitrary certificate rotation.

1. Establish a healthy current quorum and inspect authenticated membershipStatus. Identify an unused pre-pinned slot with an independently protected key and database volume.
2. When removing a voter would leave fewer than three voters, first start the spare as a learner and promote it using the existing committed joint-consensus transition. Otherwise the surviving quorum may remove the failed voter first.
3. Remove the failed slot through committed joint consensus, using the expected membership mask and configuration index. Confirm the final configuration; an accepted proposal is not sufficient. The current leader cannot be removed through the existing API.
4. Submit identityRetire with the removed slot, expectedEpoch (canonical decimal string), and activeFingerprint. This is irreversible within this deployment. Verify the committed revoked record and fixedAllowedMask on the surviving nodes before treating the slot as retired. Do not retry by restoring old identity records.
5. Where a spare has not already joined, start it with its own pre-pinned credentials, independent local registry and explicitly new database. Allow snapshot/log catch-up, then promote using the existing membership protocol. Verify a fresh quorum-committed write and recovery.

Up-to-date peers deny the retired original certificate and do not accept re-promotion of its slot. Incoming snapshots must preserve the already trusted credential-history prefix, monotonic epochs and revocation state. The independent local security floor also rejects a database backup older than observed security state, but it does not prevent simultaneous rollback of both volumes or a copied identity on another host. A stale partition may not know about a remote retirement. Safety relies on the existing non-Byzantine Raft quorum assumptions and the remaining healthy members enforcing current state.

There are only seven preconfigured slots. Retirement consumes a slot permanently; this is a bounded spare-slot replacement strategy, not indefinite rolling renewal, a general distributed fencing service or recovery after loss of quorum. Do not provision a second instance with the same identity, delete its independent registry, or use an old CA/key to create a replacement. That bounded spare-slot procedure does not provide unlimited slot reuse or recovery after loss of quorum; same-slot rotation and recovery are described separately below.

## Controlled same-slot certificate rotation (separate experimental mode)

For clusters provisioned from the outset with `RAFTDB_ROTATION_EXPERIMENT=1`, the experimental procedure is:

1. Generate a fresh private key locally and obtain a new trusted CA certificate. Keep the original genesis pin directory unchanged; store the new certificate/key at separate protected paths.
2. Stage the new certificate through the authenticated challenge/proof/stage API. Confirm the committed stage on the target and current quorum.
3. Remove the target from voting membership through joint consensus. Promote a spare first if needed to maintain three voters. Confirm that the target's intact journal has applied the stable exclusion and staged credential. Stop the target.
4. Commit identityActivate on the current leader, checking the exact staged fingerprint and expected epoch. Confirm the new active fingerprint on the surviving quorum. Do not interpret HTTP 202 as commitment.
5. Resume the same slot using its original database, independent identity directory, and new peer TLS certificate/key paths. Keep the genesis manifest immutable. Do not initialize a blank database. The node uses a restricted non-voting catch-up path until it has applied activation.
6. Confirm the new active fingerprint, non-voting status, catch-up completion and a current committed write. Use the authenticated membershipPropose API with fresh membership CAS; the legacy local promotion command is intentionally blocked for rotated learners. Verify final membership and a subsequent restart with the new key.

If the journal did not persist the exclusion/stage, the new credential must not be used to bootstrap a voter. Use the separate spare-slot procedure instead. This mode is not interchangeable with earlier experimental database/identity bindings. Native, pipe-host, actual Wasmer and network-namespace recovery tests pass in GitHub CI. The path remains experimental and retains the existing quorum assumptions; physical-host and power-loss validation remain open. There is no live in-place key reload. Same-slot lost-disk recovery is documented separately below and requires intact independent identity records.

## Same-slot lost-disk recovery and first enrollment (experimental)

The opt-in rotation experiment supports offline recovery after database-volume loss and first provisioning for a genesis-declared empty slot. Lost-disk recovery requires the enrollment binding and a surviving copy of each independent floor. First enrollment creates its initial floors under the signed-checkpoint protocol. Recovery commands hold that slot's exclusive lease. They do not start a listener or guest, and they publish a non-voting database only after offline verification.

### Mirror the independent floors

On an experimental native host or Wasmer sidecar, set `RAFTDB_IDENTITY_FLOOR_MIRROR_DIR` to a second private directory owned by the service user with mode `0700`. Put it on a separate persistent volume to protect the floor copies from a shared storage failure. A healthy existing slot can enable mirroring on an ordinary restart while both original floors and the database are intact. A new slot can set the directory at enrollment. Once enabled, use the same path for every start and offline recovery command for that slot.

Each update syncs the mirror before the primary and finishes both writes before the updated state can be used by the network. A missing copy is filled from the surviving floor as part of ordinary startup or signed offline publication. If the mirror holds a newer update after an interruption, it must extend the primary's vote and credential history. A malformed record or a regressed mirror stops recovery. If a volume has been lost, mount a fresh directory at the bound path before restarting or recovering the slot.

Never initialize a previously voting identity from an empty database or copy another node's journal, token or private key. Before recovery, a healthy quorum must remove the target through joint consensus and authorize a fresh credential. Keep the target excluded from the stable voter set throughout checkpoint authorization and publication. Use a separate independently trusted recovery authority. It must attest current committed state and exclusion. A majority of current voters must endorse the exact matching checkpoint. The authority private key is never provided to RaftDB.

### Offline commands

Run the experimental native executable for both native and Wasmer targets. Set `RAFTDB_ROTATION_EXPERIMENT=1`, the correct `RAFTDB_CLUSTER_ID`, the original `RAFTDB_IDENTITY_DIR`, and `RAFTDB_IDENTITY_MODE=resume`.

```text
raftdb-identity-experiment --recovery-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR
raftdb-identity-experiment --enrollment-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR
raftdb-identity-experiment --recovery-renew-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR
raftdb-identity-experiment --recovery-manifest CHECKPOINT SLOT NONCE ISSUED EXPIRES
raftdb-identity-experiment --enrollment-manifest CHECKPOINT SLOT NONCE ISSUED EXPIRES
raftdb-identity-experiment --recovery-endorse CHECKPOINT MANIFEST_HEX CERT KEY
raftdb-identity-experiment --recovery-import DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE
raftdb-identity-experiment --enrollment-import DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE
raftdb-identity-experiment --recovery-renew DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE
raftdb-identity-experiment --recovery-resume DB SLOT INITIAL PORT native|wasmer PIN_DIR
```

For disk recovery, the original database and SQLite sidecars must be absent. The local challenge is valid for at most 300 seconds. Export checkpoints independently from a majority of current voters. Each endorsement must use that voter's own matching checkpoint and active peer credential. Save exports and bundles as sensitive database contents with private file permissions. The independent authority signs the exact canonical manifest and checkpoint evidence only after verifying current stable membership, target exclusion, credential history and recovery policy.

The importer supports repeated recoveries when the independently stored credential history proves the previous active certificate and key. It requires a newer credential epoch and a different key. Previously rotated legacy floors that do not contain active fingerprints fail closed; do not delete the floor or infer the missing credential.

### First enrollment of an unconfigured slot (experimental)

Provision a new rotation-mode cluster with the same `RAFTDB_CLUSTER_ID`, initial voter count and immutable `RAFTDB_GENESIS_EMPTY_MASK` on every host. The mask is a decimal bitmask of slots without genesis credentials; for example, `24` declares slots 3 and 4 empty. Initial voters still require their genesis pins. Keep declared-empty slots absent from the genesis pin directory for the life of the cluster.

1. Issue a CA-signed peer certificate and generate its key for the target slot. As a `security-admin`, send `identityChallenge` with `action` `enroll`, `expectedEpoch` `"0"`, the slot and the certificate fingerprint. Sign the returned message bytes with the candidate private key. Send `identityEnroll` with the slot, expected epoch, nonce, certificate and public-key fingerprints, certificate DER and proof signature. Use lowercase hex for fingerprints, DER, nonce and signature. Confirm `membershipStatus` reports the credential at epoch 1 and the slot remains outside the voter set.
2. On the target, keep the local registry on separate private storage and obtain an `--enrollment-challenge`. Its database and SQLite sidecars must be absent.
3. Export identical committed checkpoints from a majority of current voters. Build the matching enrollment manifest, collect endorsements using each voter's active credential, and obtain an independent authority signature after verifying current membership and target exclusion.
4. Assemble a private bundle with exactly `checkpoint`, `manifest`, `authoritySignature` and `endorsements`. Run `--enrollment-import` on the target. Resume the service with its enrolled credential. It starts as a restricted learner; use authenticated `membershipPropose` only after catch-up and a fresh replication fence.

### Publication, interruption and renewal

The importer validates the signed checkpoint, voter quorum, replacement key and CA trust. It builds a private SQLite file in the destination directory, binds the original local token and target runtime, fsyncs the prepared file, and records its exact digest and manifest in a token-bound pending-publication record. It then consumes the nonce and advances both independent floors before Linux `renameat2(RENAME_NOREPLACE)` publication and directory fsync. It never overwrites a live database or starts consensus. Ordinary startup is fenced while a pending-publication record exists.

If the process exits during publication, run `--recovery-resume` with the original identity directory and slot lease. Resume accepts only the one recorded scratch file or destination with the exact recorded digest and a still-valid authorization. It idempotently advances the same floors, completes the no-replace rename if needed, fsyncs the directory and clears the fence. Do not edit the pending record, restore older floors or manually move files.

If that authorization expires, startup remains fenced. Run `--recovery-renew-challenge` against the exact pending file, obtain fresh matching checkpoints and endorsements from a majority, and obtain a new independent authority signature. Renewal must match the prior file, snapshot, registry, stable voter set, credential and term. Use `--recovery-renew` to record the new approval and complete publication; `--recovery-resume` can continue an interruption while that approval remains valid. Missing, ambiguous or changed files, or changed membership, fail closed. Use a separately approved spare if the checkpoint no longer matches.

If the challenge record alone is missing, renewal can issue a fresh nonce once the pending manifest expires. Keep the pending record and the prepared file. Use the `firstEnrollment` value returned by the renewal challenge to select `--enrollment-manifest` or `--recovery-manifest`. Collect fresh endorsements and an independent authority signature for that manifest. For an already enrolled slot, both independent floors still have to survive. When the enrollment binding is missing but other slot records survive, explicit initialization refuses to issue a new token.

### Limits and verification

Native and Wasmer fault tests cover process exits and file loss. Physical multi-host and power-loss validation remain open. Mirroring covers the hard-state and security records. It still requires the original binding and an intact pending publication record if an import was interrupted. If no copy of either floor survives, the slot must stay offline. A database or checkpoint can omit an earlier vote, so rebuilding from either could permit a second vote in one term. With a healthy quorum, retire that identity and use a distinct pre-pinned spare. Simultaneous rollback of all copies, copied credentials, compromised hosts and quorum loss remain outside this recovery procedure.
