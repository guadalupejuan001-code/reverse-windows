#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mx="$1/deps/mundo-X/pc-android/native"
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/director_test.cpp" -o "$RUNNER_TEMP/director_test" -pthread -lz
"$RUNNER_TEMP/director_test"
