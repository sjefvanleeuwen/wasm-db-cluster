# RaftDB preview packages

Choose a Linux x86-64 archive for Ubuntu 24.04 or a compatible environment. Each archive contains a `BUILD-REVISION` file with the exact source commit. Keep the data directory separate from the extracted package.

| Archive | Contents | Runtime requirements |
|---|---|---|
| `raftdb-preview-native-linux-x86_64-*.tar.gz` | Standalone CLI, fixed-membership Raft host, pre-pinned dynamic Raft host | `libsqlite3-0`, `libssl3t64`, `libstdc++6` |
| `raftdb-preview-wasmer-linux-x86_64-*.tar.gz` | Standalone WASI module, fixed and dynamic WASI Raft guests and Linux sidecars, launch scripts | Wasmer 7.5.0 with Cranelift, Bash, `libssl3t64`, `libstdc++6` |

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

The preview includes the fixed and pre-pinned dynamic modes. Enrollment of empty slots, credential rotation and the identity dashboard use the separately built experimental mode. Native SQLite data, journals, and snapshots need storage-level encryption for sensitive data.

## Back up and replace a package

For a standalone database, use SQLite's backup command. This example backs up to a new file, opens that copy with the replacement package, and checks the latest revision. The `sqlite3` command-line tool is needed for the backup step.

```sh
sqlite3 "$db" '.backup raftdb-backup.sqlite'
"$cli" "$PWD/raftdb-backup.sqlite" latest
```

Extract a newer build beside the old build and run the standalone workflow against a restored copy before changing the executable used with your data. For Raft membership, node disk loss, and identity records, use the separate [recovery procedures](RECOVERY.md). Keep the data, certificates and keys, and independent identity records outside the package directories.

## Build the archives locally

Run on Linux x86-64 from a committed checkout. Build native binaries using `build-core.sh`. For the Wasmer package, build the WASI modules with `build-wasi.sh`, and compile the two sidecar binaries as in [the WASI workflow](https://github.com/sjefvanleeuwen/wasm-db-cluster/blob/main/.github/workflows/wasi.yml). Then package each built runtime.

```sh
bash package-preview.sh native /path/to/preview-output
bash package-preview.sh wasmer /path/to/preview-output
```

Packaging runs the standalone persistence and three-process mTLS tests against the extracted archive before writing the archive and checksum to the output directory.
