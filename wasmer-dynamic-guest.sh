#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
MODULE="${RAFTDB_WASI_RAFT_MODULE:-$ROOT/wasi-dist/raftdb-raft-dynamic.wasm}"
WASMER="${WASMER:-wasmer}"
if [ "$#" -eq 12 ]; then
  : "${RAFTDB_WASI_RAFT_MODULE:?Explicit experimental module required for cluster ID argument}"
elif [ "$#" -ne 7 ]; then
  echo "Usage: wasmer-dynamic-guest.sh /absolute/path/database.sqlite id peers port pin-manifest identity-mode identity-token [experimental-cluster-id public-key-manifest local-certificate local-public-key rotation-mode]" >&2; exit 1
fi
case "$1" in /*) ;; *) echo "Absolute database path required" >&2; exit 1;; esac
DIR="$(cd "$(dirname "$1")" && pwd)"
exec "$WASMER" run "$MODULE" --cranelift --enable-exceptions --volume "$DIR:$DIR" -- "$@"
