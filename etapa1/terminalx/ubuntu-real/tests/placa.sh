#!/usr/bin/env bash
# Se ejecuta en el equipo de pruebas con el árbol de Prime ya restaurado.
set -euo pipefail
dir=$(cd "$(dirname "$0")" && pwd)
prime=$(realpath -e "${1:?ruta al árbol restaurado Fuentes/Prime}")
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
cd "$prime"
flags=(-std=c++17 -O1 -pthread -frounding-math -DMUNDO_X_PC_STATE_RAM=1
    -DMUNDO_X_RAM_BUS_BITS=512 -DMUNDO_X_ETHER_UNIFIED_READ_PROBE=1
    -DMUNDO_X_RAM_BUS512_BULK=1 -DMUNDO_X_RAM_BUS512_REFINEMENT=1
    -DREVERSE_WINDOWS_VRAM_BUS512_BULK=1 -DREVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=1
    -DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1 -DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0
    -DMUNDO_X_PC_ETHER_NEXT=1 -DREVERSE_WINDOWS_QRAM_PACKED=1 -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1
    -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=128000000ULL -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512U
    -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64
    -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=1
    -I src -I deps/mundo-X/pc-android/native -I deps/mundo-X/native/include
    -I deps/Virtual-qSSD-/include -I deps/GPU-VIRTUAL/include)
g++ "${flags[@]}" "$dir/tx-ram.cpp" -lz -o "$out/ram"
"$out/ram"
if [[ $# -gt 1 ]]; then
    cd - >/dev/null
    disk=$(realpath -e "$2")
    cd "$prime"
    g++ "${flags[@]}" "$dir/persistencia.cpp" -lz -o "$out/disco"
    before=$(sha256sum <"$disk")
    "$out/disco" "$disk" "${3:-prueba-64-16}"
    if "$out/disco" "$disk" "${3:-prueba-64-16}-" >/dev/null 2>&1; then
        echo 'El control negativo del disco no detectó el error' >&2
        exit 1
    fi
    [[ "$(sha256sum <"$disk")" == "$before" ]]
    echo "TX_READONLY_PASS sha256=${before%% *}"
fi
