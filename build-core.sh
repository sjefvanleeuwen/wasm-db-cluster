#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p core-dist/vendor/sqljs
"${CXX:-clang++}" --target=wasm32 -O2 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -Wl,--strip-all raft-node.cpp -o raft-node.wasm
"${CXX:-clang++}" --target=wasm32 -O3 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--strip-all query-kernel.cpp -o query-kernel.wasm
"${CXX:-clang++}" -O3 -std=c++17 query-kernel-native-test.cpp -o core-dist/query-kernel-native-test
core-dist/query-kernel-native-test
cp raft-node.wasm query-kernel.wasm core-dist/
cp node_modules/sql.js/dist/sql-wasm.js node_modules/sql.js/dist/sql-wasm.wasm core-dist/vendor/sqljs/
cp node_modules/sql.js/LICENSE core-dist/vendor/sqljs/ || true
