#!/bin/bash
set -euo pipefail
base=$(cd "$(dirname "$0")" && pwd)
p=$(cd "$1" && pwd)
tmp=$(mktemp -d "$RUNNER_TEMP"/aislar.XXXX)
trap 'rm -rf "$tmp"' EXIT
cp "$base/codec.cpp" "$tmp"
cd "$tmp"
cp -r "$p/deps/mundo-X/pc-android/native" pc
python3 - <<'PY'
from pathlib import Path
def change(name,k,v):
 f=Path(name)
 t=f.read_text()
 assert k in t,k
 f.write_text(t.replace(k,v))
change('codec.cpp','#include "pc_machine.hpp"',r'''#include <cstdlib>
#include <cstring>
static bool excluir(char op) {
  auto text=std::getenv("AISLAR");
  return text && std::strchr(text,op);
}
static const bool sin_t=excluir('T'),sin_s=excluir('S'),sin_p=excluir('P'),sin_r=excluir('R'),sin_c=excluir('C');
#include "pc_machine.hpp"''')
change('codec.cpp','  const auto& d=cpu.laplace_dispatch_stats();','''  const auto& e=cpu.evolution_stats();
  std::cout<<" term="<<e.terminal_steps<<" reads="<<e.terminal_read_steps<<" probes="<<e.terminal_trials<<" saved="<<e.terminal_saved<<" ind="<<e.induction_trials<<" col="<<e.column_trials<<" conv="<<e.convergence_trials<<" subs="<<e.substitution_steps<<" reuse_attempt="<<e.proof_trials<<" replayed="<<e.proof_steps;
  const auto& d=cpu.laplace_dispatch_stats();''')
change('pc/x86_cpu.hpp','|| integer_series_start(op)', '|| (!sin_s && integer_series_start(op))')
change('pc/x86_ether_arm64.inc','&& active->decoded->can_reuse &&', '&& !sin_t && active->decoded->can_reuse &&')
change('pc/x86_ether_arm64.inc','&& active->decoded->substitution)', '&& !sin_p && active->decoded->substitution)')
change('pc/x86_memory_law.inc','if(!rounds && needs_order && round_limit>=12','if(!sin_r && !rounds && needs_order && round_limit>=12')
change('pc/x86_memory_law.inc','if(!rounds && needs_order && with_memory && laplace_circuit_', 'if(!sin_c && !rounds && needs_order && with_memory && laplace_circuit_')
PY
mkdir -p cpu/pc-android
mv pc cpu/pc-android/native
ln -s "$p/deps/mundo-X/native" cpu/native
opt=(-O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DREV=132 -std=c++17 -w -frounding-math -Icpu/pc-android/native -Icpu/native/include codec.cpp -pthread -lz)
g++ "${opt[@]}" -o bench &
j=$!
g++ "${opt[@]}" -pg -o prof
wait "$j"
data="$p/tests/data/laplace_codec"
for round in 0 1 2 3 4 5 6 7 8;do
 order=(BASE T S P R C TS TSPRC)
 for b in {0..7};do
   tag=${order[$(((b+round*3)%8))]}
   printf '%s %s ' "$round" "$tag"
   AISLAR="$tag" ./bench "$data/guest.bin" "$data/casos.bin"
 done
done
./prof "$data/guest.bin" "$data/casos.bin" >/dev/null
gprof -p -b ./prof gmon.out | sed -n '1,55p' |cut -c1-225 > "$RUNNER_TEMP/perfil.txt"
