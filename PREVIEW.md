# RaftDB preview packages

Choose a Linux x86-64 archive for Ubuntu 24.04 or a compatible environment. Each archive contains a `BUILD-REVISION` file with the exact source commit. Keep the data directory separate from the extracted package.

| Archive | Contents | Runtime requirements |
|---|---|---|
| `raftdb-preview-native-linux-x86_64-*.tar.gz` | Standalone CLI, fixed-membership Raft host, pre-pinned dynamic Raft host | `libsqlite3-0`, `libssl3t64`, `libstdc++6` |
| `raftdb-preview-wasmer-linux-x86_64-*.tar.gz` | Standalone WASI module, fixed and dynamic WASI Raft guests and Linux sidecars, launch scripts | Wasmer 7.5.0 with Cranelift, Bash, `libssl3t64`, `libstdc++6` |
| `raftdb-preview-identity-linux-x86_64-*.tar.gz` | Experimental native identity host and offline importer, Wasmer sidecar and guest | `libsqlite3-0`, `libssl3t64`, `libstdc++6`. Wasmer 7.5.0 with Cranelift and Bash for the guest |

In a directory containing one archive and its matching checksum, verify and extract it.

```sh
sha256sum --check raftdb-preview-*.tar.gz.sha256
tar -xzf raftdb-preview-*.tar.gz
cd raftdb-preview-*/
```

## Try bitemporal reads

Run the following from the extracted directory. The Wasmer package needs an absolute database path and grants the guest access to its parent directory.

```sh
data_dir="$(mktemp -d)"
db="$data_dir/example.sqlite"
cli=./bin/raftdb-local       # native package
# cli=./wasmer-local.sh    # Wasmer package

"$cli" "$db" init
"$cli" "$db" set 1 1000 products A 0 null '{"price":100}'
"$cli" "$db" set 2 1100 products A 100 200 '{"price":85}'
"$cli" "$db" get products A 1 150
"$cli" "$db" get products A 2 150
```

The two reads return prices `100` and `85` at the same valid time, as recorded at different transaction revisions. Each CLI invocation reopens the database. The data directory shown here is temporary. For persistent use, choose a protected directory on durable storage.

## Start a Raft node

For a fixed-membership cluster, supply the database path, zero-based slot, voter count, base port, and TLS credentials. Start one process per voter with distinct paths, slots, and keys. These commands show slot zero of a three-voter cluster.

```sh
./bin/raftdb-raft-local /absolute/path/node0.sqlite 0 3 12000 \
  --tls ca.pem node0.pem node0.key ./pins

RAFTDB_WASI_GUEST="$PWD/wasmer-raft-guest.sh" \
  ./bin/raftdb-wasi-sidecar /absolute/path/node0.sqlite 0 3 12000 \
  --tls ca.pem node0.pem node0.key ./pins
```

Use the command for your package. The pin directory contains `node0.pem`, `node1.pem`, and `node2.pem`. The native Raft host and Wasmer sidecar provide mutual TLS and can enable the loopback HTTPS API with `--api`. Keep stdin available for the trusted operator protocol. For the pre-pinned dynamic host, use `bin/raftdb-raft-dynamic` or pair `bin/raftdb-wasi-dynamic-sidecar` with `wasmer-dynamic-guest.sh`. Dynamic hosts require the independent identity directory and enrollment mode described in the [RaftDB README](https://github.com/sjefvanleeuwen/wasm-db-cluster/blob/main/README.md#required-local-identity-registry-for-dynamic-hosts-r4b1).

The native and Wasmer archives above include the fixed and pre-pinned dynamic modes. The separate identity archive enables enrollment of empty slots, credential rotation and the identity dashboard. Native SQLite data, journals, and snapshots need storage-level encryption for sensitive data.

## Start the experimental identity preview

Use the identity archive for a rotation-mode cluster. Set the same `RAFTDB_CLUSTER_ID`, initial voter count, and `RAFTDB_GENESIS_EMPTY_MASK` on all nodes. Generate the 64-character hexadecimal cluster ID once per new cluster. The example uses initial voters 0–2 and declares slots 3–4 empty. The genesis pin directory contains certificates for slots 0, 1, 2, 5 and 6. Use a private identity directory with mode `0700` on independent persistent storage. Set `RAFTDB_IDENTITY_MODE=new` for the first start of each genesis voter and use `resume` for subsequent starts.

```sh
export RAFTDB_ROTATION_EXPERIMENT=1 RAFTDB_GENESIS_EMPTY_MASK=24
export RAFTDB_IDENTITY_DIR=/absolute/path/identity
export RAFTDB_IDENTITY_MODE=new
: "${RAFTDB_CLUSTER_ID:?Export the cluster ID before starting the node}"

./bin/raftdb-identity /absolute/path/node0.sqlite 0 3 12000 \
  --tls ca.pem node0.pem node0.key ./pins \
  --api 12007 api.pem api.key jwt-public.pem issuer audience key-id

RAFTDB_WASI_GUEST="$PWD/wasmer-dynamic-guest.sh" \
RAFTDB_WASI_RAFT_MODULE="$PWD/wasi-dist/raftdb-raft-identity.wasm" \
  ./bin/raftdb-wasi-identity-sidecar /absolute/path/node0.sqlite 0 3 12000 \
  --tls ca.pem node0.pem node0.key ./pins \
  --api 12007 api.pem api.key jwt-public.pem issuer audience key-id
```

Choose one runtime per node. The dashboard is at `/identity` on the node's loopback HTTPS API. Use `bin/raftdb-identity` for the offline `--enrollment-*` and `--recovery-*` commands with either runtime. Select `native` or `wasmer` in those commands to match the node being installed or recovered. Follow the [enrollment and recovery procedure](RECOVERY.md) for proof of possession, quorum endorsements, independent authority approval and explicit promotion.

## Back up and replace a package

For a standalone database, use SQLite's backup command. This example backs up to a new file, opens that copy with the replacement package, and checks the latest revision. The `sqlite3` command-line tool is needed for the backup step.

```sh
sqlite3 "$db" '.backup raftdb-backup.sqlite'
"$cli" "$PWD/raftdb-backup.sqlite" latest
```

Extract a newer build beside the old build and run the standalone workflow against a restored copy before changing the executable used with your data. For Raft membership, node disk loss, and identity records, use the separate [recovery procedures](RECOVERY.md). Keep the data, certificates and keys, and independent identity records outside the package directories.

### Upgrade an experimental identity cluster

Upgrade the voters and offline recovery tools during a coordinated maintenance window. Stop client writes and confirm stable membership and applied writes. Finish any pending offline publication with its original tools before the upgrade.

1. Stop all nodes and retain a consistent offline backup of their journals and independent identity records.
2. Update the executables and Wasmer modules together. Keep each slot's data path, identity directory and mirror, runtime, genesis pins, cluster ID, and peer endpoints. Start with `RAFTDB_IDENTITY_MODE=resume`.
3. Wait for an elected leader and check authenticated `membershipStatus`. Verify the expected voter set, credential epochs, and a known historical read before reopening the cluster to clients.

The upgraded host reads earlier snapshots and replays version 2 identity commands. A voter can report an older completion receipt if its saved snapshot or retained log contains the evidence. A voter whose older snapshot and log lack that evidence can confirm the current identity state through `membershipStatus`. New version 3 commands produce receipts that travel through snapshot transfer and signed recovery checkpoints. Previous local receipts remain available on the voters that recorded them. Preserve current independent floors during any subsequent recovery. See the [recovery guide](RECOVERY.md) for rollback boundaries.

## Build the archives locally

Run on Linux x86-64 with a C++17 compiler and the SQLite, OpenSSL and nlohmann-json development headers. Packaging extracts the current Git commit into a private build directory and compiles the binaries from that source. For the Wasmer and identity targets, set `WASI_SDK_PATH` and `SQLITE_SOURCE` and make Wasmer available on `PATH`.

```sh
bash package-preview.sh native /path/to/preview-output
bash package-preview.sh wasmer /path/to/preview-output
bash package-preview.sh identity /path/to/preview-output
```

The native and Wasmer package checks run standalone persistence, three-process mTLS and dynamic membership tests from the extracted archive. The identity target verifies signed first enrollment, catch-up, authenticated promotion and restart using both runtimes after extraction. Packaging writes the archive and checksum to the output directory only after its checks pass.
