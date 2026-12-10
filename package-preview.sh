#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
  echo "Usage: $0 native|wasmer|identity OUTPUT_DIR" >&2
  exit 1
fi
target=$1
if [ "$target" != native ] && [ "$target" != wasmer ] && [ "$target" != identity ]; then
  echo "Unknown preview target: $target" >&2
  exit 1
fi
umask 022
repository="$(cd "$(dirname "$0")" && pwd)"
if [ "$(uname -s)-$(uname -m)" != Linux-x86_64 ]; then
  echo 'Preview packages are built on Linux x86-64.' >&2
  exit 1
fi
if [ "$target" != native ]; then
  WASI_SDK_PATH="$(realpath "${WASI_SDK_PATH:?Set WASI_SDK_PATH}")"
  SQLITE_SOURCE="$(realpath "${SQLITE_SOURCE:?Set SQLITE_SOURCE}")"
  JSON_INCLUDE="$(realpath "${JSON_INCLUDE:-/usr/include}")"
  export WASI_SDK_PATH SQLITE_SOURCE JSON_INCLUDE
fi
revision="$(git -C "$repository" rev-parse --verify HEAD)"
name="raftdb-preview-$target-linux-x86_64-${revision:0:12}"
archive="$name.tar.gz"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
stage="$work/$name"
root="$work/source"
mkdir -- "$stage" "$stage/bin" "$root"
git -C "$repository" archive "$revision" | tar -xf - -C "$root"

(
  cd "$root"
  build_native_host(){
    local output=$1
    shift
    "${CXX:-clang++}" -O2 -std=c++17 "$@" native-raft-runtime.cpp raft-node.cpp query-kernel.cpp \
      -pthread -lsqlite3 -lssl -lcrypto -o "$stage/bin/$output"
  }
  build_sidecar(){
    local output=$1
    shift
    "${CXX:-clang++}" -O2 -std=c++17 "$@" native-wasi-sidecar.cpp -pthread -lssl -lcrypto -o "$stage/bin/$output"
  }
  case "$target" in
    native)
      "${CXX:-clang++}" -O2 -std=c++17 native-runtime.cpp query-kernel.cpp -lsqlite3 -o "$stage/bin/raftdb-local"
      build_native_host raftdb-raft-local
      build_native_host raftdb-raft-dynamic -DRAFTDB_DYNAMIC_MEMBERSHIP
      ;;
    wasmer)
      mkdir -- "$stage/wasi-dist"
      build_sidecar raftdb-wasi-sidecar
      build_sidecar raftdb-wasi-dynamic-sidecar -DRAFTDB_DYNAMIC_MEMBERSHIP
      bash build-wasi.sh
      install -m 755 wasmer-local.sh wasmer-raft-guest.sh wasmer-dynamic-guest.sh "$stage/"
      install -m 644 wasi-dist/raftdb-local.wasm wasi-dist/raftdb-raft-guest.wasm \
        wasi-dist/raftdb-raft-dynamic.wasm "$stage/wasi-dist/"
      ;;
    identity)
      mkdir -- "$stage/wasi-dist"
      build_native_host raftdb-identity -DRAFTDB_LINKED_HOST -DRAFTDB_DYNAMIC_MEMBERSHIP -DRAFTDB_IDENTITY_LOG_EXPERIMENT
      build_sidecar raftdb-wasi-identity-sidecar -DRAFTDB_DYNAMIC_MEMBERSHIP -DRAFTDB_IDENTITY_LOG_EXPERIMENT
      bash build-wasi.sh --identity
      install -m 755 wasmer-dynamic-guest.sh "$stage/"
      install -m 644 wasi-dist/raftdb-raft-identity.wasm "$stage/wasi-dist/"
      ;;
  esac
)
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
    python3 "$root/native-membership-tests.py" "$PWD/bin/raftdb-raft-dynamic"
  elif [ "$target" = wasmer ]; then
    unset RAFTDB_WASI_MODULE RAFTDB_WASI_RAFT_MODULE
    python3 "$root/native-runtime-tests.py" "$PWD/wasmer-local.sh"
    RAFTDB_WASI_GUEST="$PWD/wasmer-raft-guest.sh" \
      python3 "$root/native-raft-tests.py" "$PWD/bin/raftdb-wasi-sidecar" "$PWD/wasmer-local.sh" --tls
    RAFTDB_WASI_GUEST="$PWD/wasmer-dynamic-guest.sh" \
      python3 "$root/native-membership-tests.py" "$PWD/bin/raftdb-wasi-dynamic-sidecar"
  else
    unset RAFTDB_IDENTITY_TRANSPORT_TEST RAFTDB_IDENTITY_DASHBOARD_TEST
    args=(--identity-experiment --rotation-experiment --enrollment --preview-smoke)
    export RAFTDB_RECOVERY_IMPORTER="$PWD/bin/raftdb-identity"
    RAFTDB_RECOVERY_RUNTIME=native python3 "$root/native-membership-tests.py" "$RAFTDB_RECOVERY_IMPORTER" "${args[@]}"
    RAFTDB_RECOVERY_RUNTIME=wasmer RAFTDB_WASI_GUEST="$PWD/wasmer-dynamic-guest.sh" \
      RAFTDB_WASI_RAFT_MODULE="$PWD/wasi-dist/raftdb-raft-identity.wasm" \
      python3 "$root/native-membership-tests.py" "$PWD/bin/raftdb-wasi-identity-sidecar" "${args[@]}"
  fi
)

(
  cd "$work"
  sha256sum "$archive" > "$archive.sha256"
  sha256sum --check "$archive.sha256"
)
mkdir -p -- "$2"
install -m 644 "$work/$archive" "$work/$archive.sha256" "$2/"
