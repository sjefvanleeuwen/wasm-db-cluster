#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
  echo "Usage: $0 native|wasmer OUTPUT_DIR" >&2
  exit 1
fi
target=$1
if [ "$target" != native ] && [ "$target" != wasmer ]; then
  echo "Unknown preview target: $target" >&2
  exit 1
fi
umask 022
root="$(cd "$(dirname "$0")" && pwd)"
if [ "$(uname -s)-$(uname -m)" != Linux-x86_64 ]; then
  echo 'Preview packages are built on Linux x86-64.' >&2
  exit 1
fi
if ! git -C "$root" diff --quiet HEAD --; then
  echo 'Commit the tracked source changes before creating a preview package.' >&2
  exit 1
fi
revision="$(git -C "$root" rev-parse --verify HEAD)"
name="raftdb-preview-$target-linux-x86_64-${revision:0:12}"
archive="$name.tar.gz"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
stage="$work/$name"
mkdir -- "$stage"

case "$target" in
  native)
    mkdir -- "$stage/bin"
    install -m 755 "$root/core-dist/raftdb-local" "$root/core-dist/raftdb-raft-local" \
      "$root/core-dist/raftdb-raft-dynamic" "$stage/bin/"
    ;;
  wasmer)
    mkdir -- "$stage/bin" "$stage/wasi-dist"
    install -m 755 "$root/wasi-dist/raftdb-wasi-sidecar" "$root/wasi-dist/raftdb-wasi-dynamic-sidecar" "$stage/bin/"
    install -m 755 "$root/wasmer-local.sh" "$root/wasmer-raft-guest.sh" "$root/wasmer-dynamic-guest.sh" "$stage/"
    install -m 644 "$root/wasi-dist/raftdb-local.wasm" "$root/wasi-dist/raftdb-raft-guest.wasm" \
      "$root/wasi-dist/raftdb-raft-dynamic.wasm" "$stage/wasi-dist/"
    ;;
esac
install -m 644 "$root/PREVIEW.md" "$root/RECOVERY.md" "$root/SECURITY.md" "$stage/"
printf '%s\n' "$revision" > "$stage/BUILD-REVISION"
tar --format=gnu --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$work" -cf - "$name" \
  | gzip -n > "$work/$archive"

# Exercise what users extract, starting outside the source tree.
unpacked="$work/unpacked preview"
mkdir -- "$unpacked"
tar -xzf "$work/$archive" -C "$unpacked"
(
  cd "$unpacked/$name"
  if [ "$target" = native ]; then
    python3 "$root/native-runtime-tests.py" "$PWD/bin/raftdb-local"
    python3 "$root/native-raft-tests.py" "$PWD/bin/raftdb-raft-local" "$PWD/bin/raftdb-local" --tls
  else
    unset RAFTDB_WASI_MODULE RAFTDB_WASI_RAFT_MODULE
    python3 "$root/native-runtime-tests.py" "$PWD/wasmer-local.sh"
    RAFTDB_WASI_GUEST="$PWD/wasmer-raft-guest.sh" \
      python3 "$root/native-raft-tests.py" "$PWD/bin/raftdb-wasi-sidecar" "$PWD/wasmer-local.sh" --tls
  fi
)

(
  cd "$work"
  sha256sum "$archive" > "$archive.sha256"
  sha256sum --check "$archive.sha256"
)
mkdir -p -- "$2"
install -m 644 "$work/$archive" "$work/$archive.sha256" "$2/"
