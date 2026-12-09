#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s core-dist/raft-node.wasm
test -s core-dist/vendor/sqljs/sql-wasm.wasm
test -s core-dist/vendor/sqljs/sql-wasm.js
mkdir -p dist
cp -R core-dist/. dist/
python3 frontend/build.py
touch dist/.nojekyll
