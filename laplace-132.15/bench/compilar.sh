#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
P=$(realpath "$1")
mkdir -p "$2"
stage=$(realpath "$2")
cd "$P"
# El banco guardó la referencia histórica de Mundo X antes del commit final.
# Una copia suelta no debe heredar el SHA de la rama contenedora.
if [[ -d deps/mundo-X/.git ]]; then
  mx_sha=$(git -C deps/mundo-X rev-parse HEAD)
else
  mx_sha=$(python3 -c 'import json; print(next(c["commit"] for c in json.load(open("config/dependencies.lock.json"))["components"] if c["key"]=="mundo_x"))')
fi
python3 scripts/prepare_quantum_ram_compat.py --mundo-x deps/mundo-X --reverse-pc deps/REVERSE-PC --output "$stage/compat"
sed '/std::uint64_t session_steps() const/i\  const PcMotherboardC06\& bench_board() const noexcept {return *board_;}' src/android_boot_session.hpp > "$stage/android_boot_session.hpp"
defs="-std=c++17 -O3 -DNDEBUG -w -frounding-math -pthread -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DMUNDO_X_RAM_BUS512_REFINEMENT=1 -DMUNDO_X_ETHER_UNIFIED_READ_PROBE=1 -DMUNDO_X_RAM_BUS512_BULK=1 -DREVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=1 -DREVERSE_WINDOWS_VRAM_BUS512_BULK=1 -DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1 -DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0 -DMUNDO_X_CI_MULSUB32_HOOK=1 -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=32000000ULL -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512U -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512ULL -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64U -DMUNDO_X_ETHER_BULK_RULE_READ=1 -DMUNDO_X_ETHER_DENSE_WRITE_REUSE=1 -DREVERSE_WINDOWS_QSSD_READ_EXTENTS=1 -DREVERSE_WINDOWS_QSSD_REPEAT_HASH=0 -DREVERSE_WINDOWS_QSSD_DIGEST8=1 -DREVERSE_WINDOWS_NVME_PRP_SCRATCH=1 -DREVERSE_WINDOWS_GPU_CONTIGUOUS_COPY=0 -DREVERSE_WINDOWS_GPU_RESIDENT_PRESENT=1 -DREVERSE_WINDOWS_GPU_READ_VIEW=1 -DREVERSE_WINDOWS_GPU_WRITE_VIEW=1"
g++ $defs -ffp-contract=off -fvisibility=hidden -I"$stage/compat" -Isrc -Ideps/REVERSE-PC/src -Ideps/mundo-X/native/include -Ideps/mundo-X/pc-android/native -c src/quantum_ram_authority.cpp -o "$stage/qram.o"
g++ $defs -DMUNDO_X_PC_ETHER_NEXT=1 -DREVERSE_WINDOWS_QRAM_PACKED=1 -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1 -DPRIME_HAVE_LIBTPMS=1 -DPRIME_HAVE_OPENSSL=1 -DREVERSE_WINDOWS_GLES_GUEST=1 -DEGL_NO_X11=1 -DREVERSE_MUNDO_X_SOURCE_SHA=\"$mx_sha\" -I"$stage" -I"$root/sdk/usr/include" -Isrc -Itests -Ideps/mundo-X/pc-android/native -Ideps/mundo-X/native/include -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src "${RUNNER:-$root/bench/arranque.cpp}" qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp deps/mundo-X/native/src/{ether_transform,ether_neon}.cpp "$stage/qram.o" "$root/sdk/usr/lib/x86_64-linux-gnu/libtpms.a" -lcrypto -ldl -lz -pthread -l:libEGL.so.1 -l:libGLESv2.so.2 -o "$stage/run"
