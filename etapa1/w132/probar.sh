#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
prime=$(cd "$1" && pwd)
mx="$prime/deps/mundo-X"
tmp=$(mktemp -d "${RUNNER_TEMP:-/tmp}/laplace132.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/base"
git -C "$mx" archive 3367a697c6004f575792aacc51282b30b1966b79 | tar -x -C "$tmp/base"
(cd "$prime"; sha256sum -c "$here/fuentes.sha256")
build() {
  local root="$1" source="$2" target="$3"
  shift 3
  g++ -std=c++17 -O2 -w -DNDEBUG -frounding-math -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 \
    -I"$root/pc-android/native" -I"$root/native/include" "$source" "$@" -o "$tmp/$target" -pthread -lz
}
build "$tmp/base" "$here/../w131/comprobar.cpp" baseline -DSCALAR_130 &
reference=$!
build "$mx" "$here/../w131/comprobar.cpp" comprobar
wait "$reference"
"$tmp/baseline" > "$tmp/original"
"$tmp/comprobar" | tee "$tmp/candidate"
diff -u <(grep '^STATE ' "$tmp/original") <(grep '^STATE ' "$tmp/candidate")
grep -q SIMD_PASS "$tmp/candidate"
echo SCALAR_130_VS_132_PASS
build "$mx" "$here/../w130/series_test.cpp" regression &
previous=$!
build "$mx" "$here/../w131/medir.cpp" medir
wait "$previous"
"$tmp/regression"
"$tmp/medir"
for t in x86_sse_fp32_test x86_c09r1_stage4_mxcsr_test x86_c09r1_stage4_sse2_misc_test x86_sse_legacy_forms_test; do
  build "$mx" "$mx/pc-android/native/tests/$t.cpp" "$t"
  "$tmp/$t"
done
for t in induccion enteros bucles sustitucion convergencia columnas mascaras exclusion terminal soporte; do
  build "$mx" "$here/$t.cpp" "$t"
  "$tmp/$t"
done
if [ "$(uname -m)" = aarch64 ]; then
  for t in x86_ether_arm64_test x86_ether_cache_abi_test; do
    build "$mx" "$mx/pc-android/native/tests/$t.cpp" "$t"
  done
  # This upstream fixture predates BusMutex. Adapt both the lock and
  # its owner in a temporary source, leaving the generator and oracle intact.
  sed -e 's/std::mutex/cosmic_pc::BusMutex/g' -e '/cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);/a\    cpu.set_law_composer(true);' \
    "$mx/pc-android/native/tests/x86_ether_fuzz_test.cpp" > "$tmp/fuzz.cpp"
  build "$mx" "$tmp/fuzz.cpp" x86_ether_fuzz_test
  "$tmp/x86_ether_cache_abi_test"
  "$tmp/x86_ether_arm64_test" --generation-metadata
  "$tmp/x86_ether_arm64_test" --segment-alu
  "$tmp/x86_ether_arm64_test" --cache-only
  "$tmp/x86_ether_fuzz_test" --programs 2000
  "$tmp/x86_ether_fuzz_test" --programs 2000 --memory-chains on --seed 1325
fi
echo LAPLACE_132_PASS
