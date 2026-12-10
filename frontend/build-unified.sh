#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
: "${SQLITE_SOURCE:?Set SQLITE_SOURCE to the extracted official SQLite source}"
: "${JSON_INCLUDE:=/usr/include}"
SQLITE="$(realpath "$SQLITE_SOURCE")"
mkdir -p .browser-build/include dist
command -v emcc >/dev/null
command -v em++ >/dev/null
cp -R "$JSON_INCLUDE/nlohmann" .browser-build/include/
(
 cd "$SQLITE"
 ./configure --disable-shared --disable-readline
 make -j2 sqlite3.c
)
emcc -O2 -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_TEMP_STORE=3 -DSQLITE_DEFAULT_MEMSTATUS=0 -I"$SQLITE" -c "$SQLITE/sqlite3.c" -o .browser-build/sqlite3.o
em++ -O2 -std=c++17 -fexceptions -DRAFTDB_LINKED_HOST -DRAFTDB_DYNAMIC_MEMBERSHIP \
 -I"$SQLITE" -I"$ROOT/.browser-build/include" \
 frontend/browser-runtime.cpp raft-node.cpp query-kernel.cpp .browser-build/sqlite3.o \
 --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createRaftDb -sENVIRONMENT=web,worker \
 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=67108864 -sSTACK_SIZE=4194304 \
 -sFORCE_FILESYSTEM=1 -sEXPORTED_FUNCTIONS='["_br_abi","_br_open","_br_call","_br_close"]' \
 -sEXPORTED_RUNTIME_METHODS='["ccall","FS"]' -o dist/raftdb-unified.js
cp frontend/unified-host.js frontend/unified.html dist/

# Promote the tested unified engine to the root dashboard. The legacy
# browser-compatible modules remain on reference.html for regression tests.
python3 frontend/build-dashboard.py
cp frontend/dashboard.js dist/
touch dist/.nojekyll
