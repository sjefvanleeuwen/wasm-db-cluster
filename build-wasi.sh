#!/usr/bin/env bash
# Build the same standalone native database and kernels for WASI preview 1.
# Dependencies are supplied explicitly; this script does not fetch or install them.
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$PWD"
: "${WASI_SDK_PATH:?Set WASI_SDK_PATH to wasi-sdk 34 or later}"
: "${SQLITE_SOURCE:?Set SQLITE_SOURCE to the extracted official SQLite source tree}"
: "${JSON_INCLUDE:=/usr/include}"
SDK="$(realpath "$WASI_SDK_PATH")"
SQLITE="$(realpath "$SQLITE_SOURCE")"
mkdir -p wasi-dist/include
# Do not put /usr/include (native libc headers) in the guest compiler's search path.
cp -R "$JSON_INCLUDE/nlohmann" wasi-dist/include/
(
 cd "$SQLITE"
 ./configure --with-wasi-sdk="$SDK"
 make -j2 libsqlite3.a
)
test -s "$SQLITE/libsqlite3.a"
"$SDK/bin/clang++" --target=wasm32-wasip1 -O2 -std=c++17 \
 -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false -DRAFTDB_LINKED_HOST \
 -I"$SQLITE" -I"$ROOT/wasi-dist/include" \
 native-runtime.cpp query-kernel.cpp "$SQLITE/libsqlite3.a" \
 -lunwind -Wl,-z,stack-size=4194304 -o wasi-dist/raftdb-local.wasm
"$SDK/bin/clang++" --target=wasm32-wasip1 -O2 -std=c++17 \
 -DRAFTDB_LINKED_HOST query-kernel-native-test.cpp \
 -Wl,-z,stack-size=1048576 -o wasi-dist/query-kernel-test.wasm

"$SDK/bin/clang++" --target=wasm32-wasip1 -O2 -std=c++17 \
 -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false -DRAFTDB_LINKED_HOST -DRAFTDB_WASI_PIPE \
 -I"$SQLITE" -I"$ROOT/wasi-dist/include" \
 native-raft-runtime.cpp raft-node.cpp query-kernel.cpp "$SQLITE/libsqlite3.a" \
 -lunwind -Wl,-z,stack-size=4194304 -o wasi-dist/raftdb-raft-guest.wasm

"$SDK/bin/clang++" --target=wasm32-wasip1 -O2 -std=c++17 \
 -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false -DRAFTDB_LINKED_HOST -DRAFTDB_WASI_PIPE -DRAFTDB_DYNAMIC_MEMBERSHIP \
 -I"$SQLITE" -I"$ROOT/wasi-dist/include" \
 native-raft-runtime.cpp raft-node.cpp query-kernel.cpp "$SQLITE/libsqlite3.a" \
 -lunwind -Wl,-z,stack-size=4194304 -o wasi-dist/raftdb-raft-dynamic.wasm
