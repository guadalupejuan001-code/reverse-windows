#!/usr/bin/env bash
# Prueba sin red externa, invitados, imágenes de disco ni dispositivos Android.
set -euo pipefail
dir="$(cd "$(dirname "$0")" && pwd)"
prime="$(realpath -e "${1:?directorio de Prime restaurado por etapa1/pc/restaurar.sh}")"
out="$(mktemp -d)"
trap 'rm -rf -- "$out"' EXIT
cd "$prime"
flags=(-std=c++17 -O1 -pthread -frounding-math -DMUNDO_X_PC_STATE_RAM=1
  -DMUNDO_X_RAM_BUS_BITS=512 -DMUNDO_X_ETHER_UNIFIED_READ_PROBE=1
  -DMUNDO_X_RAM_BUS512_BULK=1 -DMUNDO_X_RAM_BUS512_REFINEMENT=1
  -DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0 -DMUNDO_X_PC_ETHER_NEXT=1
  -DREVERSE_WINDOWS_QRAM_PACKED=1 -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1
  -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=0 -I src -I deps/mundo-X/pc-android/native
  -I deps/mundo-X/native/include -I deps/Virtual-qSSD-/include -I deps/GPU-VIRTUAL/include)
# El perfil packed aplaza la compactación. Esta variante ya existente del
# ensayo recorre las páginas y vuelve a comprobar cada región en las dos CPU.
patch -s -o "$out/two.cpp" tests/qrambus_two_cpu_test.cpp < "$dir/../terminalx/ubuntu-real/tests/qrambus.diff"
g++ "${flags[@]}" "$out/two.cpp" -lz -o "$out/two"
"$out/two"
g++ "${flags[@]}" "$dir/virtio.cpp" -lz -o "$out/virtio"
"$out/virtio"
