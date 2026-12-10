#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
: "${SQLITE_SOURCE:?Set SQLITE_SOURCE for the unified Emscripten build (see README)}"
command -v emcc >/dev/null
command -v em++ >/dev/null
bash build-core.sh
bash frontend/build.sh
bash frontend/build-unified.sh
