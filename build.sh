#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
"${CXX:-clang++}" --target=wasm32 -O2 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -Wl,--strip-all raft-node.cpp -o raft-node.wasm
python3 build.py
mkdir -p dist/vendor/sqljs
cp index.html raft-node.wasm dist/
cp node_modules/sql.js/dist/sql-wasm.js node_modules/sql.js/dist/sql-wasm.wasm dist/vendor/sqljs/
cp node_modules/sql.js/LICENSE dist/vendor/sqljs/ || true
touch dist/.nojekyll
