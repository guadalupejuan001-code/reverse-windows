#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
prime=$(cd "$1" && pwd)
extra=()
if grep -q coordinator_extra_steps "$prime/src/c06_motherboard.hpp"; then extra+=(-DWITH_CREDIT); fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 "$here/coordinador.py" "$prime" "$tmp/turnos.cpp"
cd "$prime"
g++ -std=c++17 -O2 -w -frounding-math -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_QRAM_PACKED=1 "${extra[@]}" -Itests -Isrc -Ideps/mundo-X/pc-android/native -Ideps/mundo-X/native/include -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src "$tmp/turnos.cpp" -pthread -lz -o "$tmp/turnos"
"$tmp/turnos"
