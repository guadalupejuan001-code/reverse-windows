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
# Requiere las cabeceras y bibliotecas EGL y GLES de Linux.
mx=deps/mundo-X
python3 scripts/prepare_quantum_ram_compat.py --mundo-x "$mx" --reverse-pc deps/REVERSE-PC --output "$out/compat"
base=()
for flag in "${flags[@]}"; do
    case "$flag" in
        -DMUNDO_X_PC_ETHER_NEXT=*|-DREVERSE_WINDOWS_QRAM_PACKED=*|-DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=*|-DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=*) ;;
        *) base+=("$flag") ;;
    esac
done
g++ -I"$out/compat" "${base[@]}" -ffp-contract=off -fvisibility=hidden -I deps/REVERSE-PC/src \
    -c src/quantum_ram_authority.cpp -o "$out/authority.o"
for src in "$mx"/native/src/{ether_transform,ether_neon}.cpp qram-lab/src/qram_prime_{probe,window}.cpp; do
    g++ "${flags[@]}" -c "$src" -o "$out/$(basename "$src" .cpp).o"
done
# The old packed profile compacts multi-page stores on a board scan. Keep
# the original test intact and verify the contents again on both CPU ports.
patch -s -o "$out/two.cpp" tests/qrambus_two_cpu_test.cpp < "$dir/qrambus.diff"
g++ "${flags[@]}" "$out/two.cpp" -lz -o "$out/two"
"$out/two"
g++ "${flags[@]}" "$dir/tx-mmio.cpp" "$out"/*.o -lz -o "$out/bus"
"$out/bus"
g++ "${flags[@]}" -DREVERSE_WINDOWS_GLES_GUEST=1 -I deps/REVERSE-PC/src -I tests \
    "$dir/tx-c08.cpp" "$out"/*.o -lz -l:libEGL.so.1 -l:libGLESv2.so.2 -o "$out/gpu"
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 "$out/gpu"
