#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
bash build-core.sh
bash frontend/build.sh
