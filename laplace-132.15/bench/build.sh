#!/usr/bin/env bash
set -euo pipefail
P=$1; file=$2; output=$3; shift 3
cd "$P"
g++ -std=c++17 -O3 -DNDEBUG -frounding-math -w -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DMUNDO_X_RAM_BUS512_BULK=1 -DREVERSE_WINDOWS_QRAM_PACKED=1 -Itests -Isrc -Ideps/mundo-X/pc-android/native -Ideps/mundo-X/native/include -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src "$file" "$@" -pthread -lz -o "../$output"
