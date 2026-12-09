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

There are only seven preconfigured slots. Retirement consumes a slot permanently; this is a bounded spare-slot replacement strategy, not indefinite rolling renewal, a general distributed fencing service or recovery after loss of quorum. Do not provision a second instance with the same identity, delete its independent registry, or use an old CA/key to create a replacement. Same-slot replacement, dynamic certificate admission and fully remote multi-host recovery remain disabled.

## Controlled same-slot certificate rotation (separate experimental mode)

For clusters provisioned from the outset with `RAFTDB_ROTATION_EXPERIMENT=1`, the experimental procedure is:

1. Generate a fresh private key locally and obtain a new trusted CA certificate. Keep the original genesis pin directory unchanged; store the new certificate/key at separate protected paths.
2. Stage the new certificate through the authenticated challenge/proof/stage API. Confirm the committed stage on the target and current quorum.
3. Remove the target from voting membership through joint consensus. Promote a spare first if needed to maintain three voters. Confirm that the target's intact journal has applied the stable exclusion and staged credential. Stop the target.
4. Commit identityActivate on the current leader, checking the exact staged fingerprint and expected epoch. Confirm the new active fingerprint on the surviving quorum. Do not interpret HTTP 202 as commitment.
5. Resume the same slot using its original database, independent identity directory, and new peer TLS certificate/key paths. Keep the genesis manifest immutable. Do not initialize a blank database. The node uses a restricted non-voting catch-up path until it has applied activation.
6. Confirm the new active fingerprint, non-voting status, catch-up completion and a current committed write. Use the authenticated membershipPropose API with fresh membership CAS; the legacy local promotion command is intentionally blocked for rotated learners. Verify final membership and a subsequent restart with the new key.

If the journal did not persist the exclusion/stage, the new credential must not be used to bootstrap a voter. Use the separate spare-slot procedure instead. This mode is not interchangeable with earlier experimental database/identity bindings. The new path remains subject to dedicated native/WASI/Wasmer regression verification, independent review and the existing quorum assumptions. There is no live in-place key reload and no same-slot lost-disk recovery.

## Planned same-slot recovery from a lost database volume

Unlike controlled rotation, complete database loss removes the committed journal proving exclusion, staged identity and election state. Do not initialize the old slot from genesis or copy a surviving node's database unchanged.

The experimental offline recovery proof verifier is the first component of a future import path. The design requires (1) a fresh challenge from the recovering host tied to intact independent floor records, (2) exclusion and activation of a fresh key under the current committed stable configuration, (3) an independently trusted recovery authority attesting the exact checkpoint and current voter set, (4) endorsements by a majority of that voter set using their active credentials, (5) exact snapshot and registry digest verification and monotonic floor checks, (6) an atomic import of a non-voting journal preserving term/vote constraints, and (7) subsequent authenticated catch-up and explicit promotion. The current component implements proof verification only. Issuance, durable challenge consumption, snapshot export/import, safe restart and end-to-end lost-disk tests are outstanding.

Use the already verified spare-slot replacement procedure instead if a node has lost its database. There is no supported mechanism for automatic recovery when the independent records or current quorum are also lost.

### Offline recovery implementation increment

The trusted local `recovery-checkpoint` command now exports stable applied checkpoints from active voters in rotation mode. The canonical signed manifest builder, matching-voter endorsement helper, independent durable single-use nonce store and compacted non-voter journal serializer are implemented. The staging transaction validates signatures, exact snapshot metadata, genesis history and the replacement private key, then stores application rows and the reconstructed journal together in a non-bootable SQLite staging artifact. Normal host startup rejects the staging application ID. Checkpoint exports contain sensitive application data; do not write them to public logs or repositories.

This is not yet a complete recover-from-lost-disk procedure. The separately trusted authority still needs provisioning and an operational signing workflow; offline nonce issuance/consumption, staging and publication are not wired into one deployable command. Final publication must hold the original slot lease, validate the intact independent floor records and previously authorized key, consume the nonce, atomically install the live binding and journal, advance independent floors, and fail closed at every interrupted boundary. Recovery from a blank disk and re-promotion remain disabled until these steps have end-to-end crash and replay tests. Continue using the separate pre-pinned spare for actual lost-disk replacement.

### Offline lost-disk importer (experimental, first recovery only)

The experimental native executable now provides offline tools for either a native or Wasmer target. Set RAFTDB_ROTATION_EXPERIMENT=1, RAFTDB_CLUSTER_ID, RAFTDB_IDENTITY_DIR and RAFTDB_IDENTITY_MODE=resume exactly as for the original enrolled node. The original slot's database and SQLite sidecars must be absent; the independently stored enrollment, security and hard-state records must be intact. The destination directory must be owned by the operator and not writable by group/others. This initial importer requires the last observed target epoch to be 1 (the original genesis credential); repeated disk-loss recovery of an already rotated slot is not supported.

Commands (use the experimental native binary; no listener or guest is launched by these commands):

```text
raftdb-identity-experiment --recovery-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR
raftdb-identity-experiment --recovery-manifest CHECKPOINT SLOT NONCE ISSUED EXPIRES
raftdb-identity-experiment --recovery-endorse CHECKPOINT MANIFEST_HEX CERT KEY
raftdb-identity-experiment --recovery-import DB SLOT INITIAL PORT native|wasmer PIN_DIR CA REPLACEMENT_CERT REPLACEMENT_KEY AUTHORITY_PUBLIC_KEY BUNDLE
```

Obtain the challenge from the failed node's independent registry while holding the existing slot lease; challenge times are UTC seconds and lifetime is at most 300 seconds. On the surviving healthy quorum remove the failed voter through joint consensus (first promote a spare if necessary to retain three voters), stage a fresh certificate with proof of possession, and commit its activation while excluded. Ensure the current configuration remains stable and excludes the recovered slot throughout authorization and import. Export matching `recovery-checkpoint` JSON from active voters using their trusted local operator interfaces. Save these sensitive files with mode 0600. Build the manifest from one matching export and the local challenge; each endorsing voter must use its own independently obtained matching export and active certificate/key, not a purported donor file from an untrusted party.

An independently trusted recovery authority must attest the current committed configuration and exact manifest, then sign the canonical manifest bytes with its separate key. This remains an external operator-controlled signing step; never use a voter key as the authority. RSA signatures must use RSA-PSS/SHA-256 with digest-length salt; ECDSA and Ed25519 are also supported by the verifier. The importer takes the trusted authority public key as a separate local argument, never from the bundle. This is a trust assumption, not automatically verified authority freshness or a distributed CA.

Assemble a private JSON bundle with exactly these fields: checkpoint (one unmodified export object), manifest (canonical lowercase hex bytes), authoritySignature (lowercase hex), endorsements (array of the signer JSON objects returned by the endorsement command). Require a majority of the attested current voters. Do not copy donor journals, identity tokens or private keys between nodes.

The importer checks the bundle and replacement key, creates and verifies a private SQLite scratch database in the target directory, reconstructs the target-specific journal and binding, fsyncs it, consumes the nonce and advances the independent floors, then publishes using Linux renameat2 with RENAME_NOREPLACE and fsyncs the destination directory. It does not start the node or admit it as a voter. Start the recovered node explicitly using the original independent directory and new certificate/key paths. Confirm non-voting status and current replication, then use authenticated membershipPropose for promotion. Verify a fresh committed write and restart.

Publication is fail-closed rather than guaranteed resumable after a crash. If the process dies after consuming the nonce or advancing the floors but before durable publication, do not roll those files back, reuse the authorization, or manually publish a leftover scratch file. Stop and use the distinct spare-slot recovery procedure; an automated interrupted-publication repair workflow is not implemented. Inspect the result if final directory fsync fails. Repeated recovery, loss of independent records, loss of quorum, hostile host/operator, and simultaneous rollback of both storage volumes remain outside the guarantees.

### Repeated disk loss and interrupted publication (experimental)

The rotation experiment now persists the last committed active certificate and public-key fingerprints for every slot in the independent security floor, separately from any staged-key catch-up override. Repeated recovery uses the recorded previous credential, not an operator-supplied previous certificate or a guess from genesis. The replacement must have a newer epoch and a different certificate/key, and the checkpoint registry must retain the independently observed credential history. Revoked slots cannot be recovered through this path.

Compatibility: a legacy epochs-only security floor may be extended with credential fingerprints only if its observed epochs are still at genesis (0/1). A previously rotated legacy floor fails closed; no automatic migration or reconstruction of unknown active fingerprints is provided. Non-rotation builds retain their original format. Do not delete the floor to force an upgrade.

Before consuming a recovery nonce, the importer now durably records the exact verified scratch file path, SHA-256 file digest, canonical signed manifest and intended credential/election floors in an independent token-bound pending-publication record. The ordinary node startup path refuses to start while this record exists, including if the destination database has already been renamed. The nonce and independent floors are advanced before no-replace rename, and the pending record is removed only after destination-directory fsync.

If an import is interrupted, while the original signed manifest and challenge are still valid, use:

```text
raftdb-identity-experiment --recovery-resume DB SLOT INITIAL PORT native|wasmer PIN_DIR
```

This command acquires the original exclusive lease, checks the pending record, verifies that exactly one of the recorded scratch file and destination exists, checks the exact file digest and private file permissions, idempotently advances the same authorized floors, completes no-replace publication if required, and fsyncs before removing the startup fence. It cannot consume that authorization for a different file, slot or credential. Do not manually edit the pending record, rename a scratch file or roll back the independent records. The external authority must ensure the target remains excluded throughout the authorization/publication window.

If the authorization expires, the pending record still blocks startup. Use `--recovery-renew-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR` to obtain a new nonce for the exact prepared or renamed file. The command rejects an absent, ambiguous or changed file. Export current checkpoints from a majority of the voters. They must match the pending snapshot, registry, stable voter set, credential and term. Use `--recovery-manifest` or `--enrollment-manifest` as indicated by the challenge's `firstEnrollment` field. Obtain fresh voter endorsements and a new signature from the independent authority attesting that the target remains excluded.

Assemble the renewed bundle as for the original import. Run `--recovery-renew DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE`. It validates the complete approval and rechecks the exact file before publication. It updates only the pending manifest and uses the existing floor and no-replace checks. An interruption after recording the new approval can be resumed with `--recovery-resume` while that approval is valid. If the checkpoint or membership has changed, use an operator-approved distinct spare. Keep the pending record intact.

CI-only fault hooks exercise process exits around publication, including after floor fsync and after recording a renewed manifest. Full power-loss and storage-controller behavior, compromised local storage and physical multi-host failover remain outside these process-exit checks.
## First enrollment of an unconfigured slot (experimental)

Provision every host in a new rotation-mode cluster with the same `RAFTDB_CLUSTER_ID`, initial voter count, and `RAFTDB_GENESIS_EMPTY_MASK`. The mask is a decimal bitmask of the slots without genesis credentials. For example, `24` leaves slots 3 and 4 empty. Set it alongside `RAFTDB_ROTATION_EXPERIMENT=1`. All initial voters need immutable genesis certificates in the pin directory. Provide routing for all seven slots. Keep each declared-empty slot absent from the pin directory for the life of the cluster, including after enrollment. This mode requires a new genesis and a distinct cluster ID.

1. Issue a CA-signed peer certificate and generate its key for the target slot. As a `security-admin`, send `identityChallenge` with `action` set to `enroll`, `expectedEpoch` set to `"0"`, the slot, and its `certificateFingerprint`. Sign the returned message bytes with the candidate private key. Send `identityEnroll` with `slot`, `expectedEpoch`, `nonce`, `certificateFingerprint`, `publicKeyFingerprint`, `certificateDer`, and `signature`. Use lowercase hex for fingerprints, DER, nonce, and signature. `identityVerify` can confirm the fingerprints using a separate challenge. Wait for `membershipStatus` to report the active credential at epoch 1 and confirm the slot is outside the voter set.
2. On the target, set `RAFTDB_IDENTITY_DIR` to its private registry directory and use resume mode. Run `--enrollment-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR` with the experimental native executable. The database and its SQLite sidecars must be absent. Keep the newly created local binding and challenge on independent storage.
3. Export identical committed checkpoints from a majority of current voters with the local `recovery-checkpoint` command. Run `--enrollment-manifest CHECKPOINT SLOT NONCE ISSUED EXPIRES`. Have each donor use `--recovery-endorse CHECKPOINT MANIFEST_HEX CERT KEY` with its corresponding checkpoint and current peer credential. Obtain the separate authority signature only after the authority independently verifies current stable membership, the exclusion of the target throughout publication, and the committed target credential. Assemble the same private bundle described above using the enrollment manifest. Checkpoints contain application history. Restrict their access.
4. Run `--enrollment-import DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE` on the target. An interruption after the pending record is written can be continued with `--recovery-resume DB SLOT INITIAL PORT native|wasmer PIN_DIR` using the exact authorized file before the challenge expires. Resume the target service with its enrolled credential. It starts as a learner and can acknowledge replication. Use authenticated `membershipPropose` to promote it after catch-up. Confirmation requires stable committed membership.

After the target has independent floors, disk loss follows the recovery procedure for an enrolled slot. Keep the original empty-slot mask and genesis pins for recovery. Loss of both the local registry and the database requires separate operational intervention.
