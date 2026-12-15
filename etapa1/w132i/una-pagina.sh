#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
prime=$(cd "$1" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 "$here/reducir.py" "$here" "$prime" "$tmp"
cd "$prime"
flags=()
if grep -q over_budget_dispatches "$prime/src/c06_motherboard.hpp"; then flags+=(-DCHECK_SHARED_CREDIT); fi
g++ "${flags[@]}" -std=c++17 -O2 -w -frounding-math -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_QRAM_PACKED=1 -Itests -Isrc -Ideps/mundo-X/pc-android/native -Ideps/mundo-X/native/include -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src "$tmp/equipo.cpp" -pthread -lz -o "$tmp/turnos"
result=0
for ((pass=1; pass<=${2:-1}; pass++)); do
    "$tmp/turnos" 1328002 1 1 512 2>&1 || result=1
done
exit "$result"
