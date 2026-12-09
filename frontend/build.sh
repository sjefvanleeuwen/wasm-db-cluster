#!/usr/bin/env bash
# Package the reference dashboard only. Never copy native executables to Pages.
set -euo pipefail
cd "$(dirname "$0")/.."
for asset in raft-node.wasm query-kernel.wasm state-machine.wasm; do test -s "core-dist/$asset"; done
test -s core-dist/vendor/sqljs/sql-wasm.wasm
test -s core-dist/vendor/sqljs/sql-wasm.js
mkdir -p dist/vendor/sqljs
cp -R core-dist/vendor/sqljs/. dist/vendor/sqljs/
python3 frontend/build.py
touch dist/.nojekyll
