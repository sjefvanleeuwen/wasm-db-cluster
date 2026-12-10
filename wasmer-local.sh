#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
MODULE="${RAFTDB_WASI_MODULE:-$ROOT/wasi-dist/raftdb-local.wasm}"
WASMER="${WASMER:-wasmer}"
if [ "$#" -eq 1 ] && [ "$1" = "--version" ]; then
 exec "$WASMER" run "$MODULE" --cranelift --enable-exceptions -- --version
fi
# Grant the guest only the database directory. The DB path must be absolute.
if [ "$#" -lt 2 ]; then echo "Usage: wasmer-local.sh /absolute/path/database.sqlite command ..." >&2; exit 1; fi
case "$1" in /*) ;; *) echo "Absolute database path required" >&2; exit 1;; esac
DIR="$(cd "$(dirname "$1")" && pwd)"
exec "$WASMER" run "$MODULE" --cranelift --enable-exceptions --volume "$DIR:$DIR" -- "$@"
