#!/usr/bin/env bash
# Correctness regression for the firmware CPU under GCC profile feedback.
# This profile is local to the synthetic fixture. It never enters a VM build.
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
  g++ -std=c++17 -O3 -mcpu=native "$profile" "$optimization" -w -frounding-math -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 \
     -I"$mx/pc-android/native" -I"$mx/native/include" "$1" -o "$2" -pthread -lz
}
# The upstream oracle runs scalar step() with no accelerator. Change the
# fixture lock type for this tree and attach the same processor laws as Prime.
sed -e 's/std::mutex/cosmic_pc::BusMutex/g' \
  -e '/cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);/a\    cpu.set_law_composer(true);cpu.enable_laplace_circuit(true);cpu.enable_private_laws(true);' \
  "$mx/pc-android/native/tests/x86_ether_fuzz_test.cpp" > "$tmp/machine.cpp"
mkdir "$tmp/counters"
profile="-fprofile-generate=$tmp/counters"
optimization=-fprofile-update=atomic
compile "$tmp/machine.cpp" "$tmp/machine"
for mode in off on;do
  seed=927321
  if [[ "$mode" == on ]];then seed=927322; fi
  "$tmp/machine" --seed "$seed" --programs 128 --memory-chains "$mode" --show 2 |tee "$output/perfil-$mode.txt"
  grep -q 'mismatches=0 .*arm64_blocks=yes' "$output/perfil-$mode.txt"
done
find "$tmp/counters" -type f -name '*.gcda' -print0 | sort -z | xargs -0 -r sha256sum > "$output/perfil.sha256"
test -s "$output/perfil.sha256"
profile="-fprofile-use=$tmp/counters"
optimization=-fprofile-partial-training
compile "$tmp/machine.cpp" "$tmp/machine"
for mode in off on; do
  seed=132706
  if [[ "$mode" == on ]]; then seed=132707; fi
  "$tmp/machine" --seed "$seed" --programs "${PROGRAMS:-10000}" --memory-chains "$mode" --show 3 2>&1 | tee "$output/maquina-$mode.txt"
  grep -q 'mismatches=0 .*arm64_blocks=yes' "$output/maquina-$mode.txt"
done
sha256sum -c "$output/perfil.sha256"
python3 - "$here" "$output" <<'PY'
from pathlib import Path
import sys
def report(fname):
 return dict(tok.split('=',1) for tok in Path(fname).read_text().split() if '=' in tok)
for mode in ('on','off'):
 f='maquina-'+mode+'.txt'
 old=report(Path(sys.argv[1]).parent/'w132g/evidencia'/f)
 new=report(Path(sys.argv[2])/f)
 for k in ('seed','programs','comparisons','reference_steps','mismatches','arm64_blocks'):
  assert old[k]==new[k],(mode,k,new[k],old[k])
 print('EQUIVALENCIA_CPU',mode,new['seed'],new['comparisons'],new['reference_steps'])
PY
