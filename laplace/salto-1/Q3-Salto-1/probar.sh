#!/usr/bin/env bash
# Uso: bash probar.sh [oraculo|maquina|control|uefi...]
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "${SALTO_ROOT:-$here}" && pwd)
cd "$root/Prime"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cxx=${CXX:-g++}
mx=deps/mundo-X
common=(-std=c++17 -DNDEBUG -frounding-math -Wno-psabi -pthread
  -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=256 -DREVERSE_WINDOWS_QRAM_PACKED=1
  -Itests -Isrc -I"$mx/pc-android/native" -I"$mx/native/include"
  -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src)
pin=()
if [[ -n "${CPU_BENCH:-}" ]]; then pin=(taskset -c "$CPU_BENCH"); fi
if (( !$# )); then set -- oraculo control maquina uefi; fi
out="${SALTO_OUT:-$here/nueva-corrida}"
mkdir -p "$out"
for name in "$@"; do
  echo "== $name ==" >&2
  case "$name" in
    oraculo)
      "$cxx" "${common[@]}" -O2 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie "$here/pruebas/oraculo.cpp" -o "$tmp/oraculo"
      ASAN_OPTIONS=detect_leaks=0 "$tmp/oraculo" | tee "$out/oraculo.txt"
      "$cxx" "${common[@]}" -O1 -fsanitize=undefined -fno-sanitize-recover=all tests/quantum_x86_carry_test.cpp -o "$tmp/carry"
      "$tmp/carry" | tee "$out/carry-q3.txt"
      ;;
    maquina)
      "$cxx" "${common[@]}" -O3 "$here/pruebas/maquina.cpp" -lz -o "$tmp/maquina"
      archivos=()
      for i in 1 2 3; do
        "${pin[@]}" "$tmp/maquina" >"$out/muestras-$i.csv" 2> >(tee "$out/maquina-$i.txt" >&2)
        archivos+=("$out/muestras-$i.csv")
      done
      python3 -B "$here/pruebas/resumir.py" "${archivos[@]}" | tee "$out/resumen.csv"
      ;;
    control)
      "$cxx" "${common[@]}" -O3 tests/quantum_x86_bench.cpp -lz -o "$tmp/control"
      "${pin[@]}" "$tmp/control" | tee "$out/control-mixto.txt"
      ;;
    uefi)
      SALTO_ROOT="$root" bash "$here/pruebas/uefi.sh" | tee "$out/uefi.txt"
      ;;
    *) echo "Banco desconocido $name" >&2; exit 2 ;;
  esac
done
