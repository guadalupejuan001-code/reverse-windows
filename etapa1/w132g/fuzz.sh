#!/usr/bin/env bash
# One deterministic ARM64 campaign. Stop on the first failing stage.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
prime="$(cd "$1" && pwd)"
mx="$prime/deps/mundo-X"
output="$2"
test "$(uname -m)" = aarch64
mkdir -p "$output"
cp "$here/fuentes.sha256" "$output/"
(cd "$prime"; sha256sum -c "$here/fuentes.sha256")
git -C "$mx" rev-parse HEAD > "$output/mundo.sha"
git -C "$prime" rev-parse 'HEAD^{tree}' > "$output/prime.tree"
echo "${GITHUB_SHA:-local}" > "$output/ensayo.sha"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
compile() {
  g++ -std=c++17 -O2 -w -frounding-math -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 \
     -I"$mx/pc-android/native" -I"$mx/native/include" "$1" -o "$2" -pthread -lz
}
compile "$here/cadenas.cpp" "$tmp/links"
"$tmp/links" "${FIRST_SEED:-1327000}" "${SITES:-4096}" 2>&1 | tee "$output/cadenas.txt"
# The upstream oracle runs scalar step() with no accelerator. Change the
# fixture lock type for this tree and attach the same processor laws as Prime.
sed -e 's/std::mutex/cosmic_pc::BusMutex/g' \
  -e '/cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);/a\    cpu.set_law_composer(true);cpu.enable_laplace_circuit(true);cpu.enable_private_laws(true);' \
  "$mx/pc-android/native/tests/x86_ether_fuzz_test.cpp" > "$tmp/machine.cpp"
compile "$tmp/machine.cpp" "$tmp/machine"
for mode in off on; do
  seed=132706
  if [[ "$mode" == on ]]; then seed=132707; fi
  "$tmp/machine" --seed "$seed" --programs "${PROGRAMS:-10000}" --memory-chains "$mode" --show 3 2>&1 | tee "$output/maquina-$mode.txt"
  grep -q 'mismatches=0 .*arm64_blocks=yes' "$output/maquina-$mode.txt"
done
