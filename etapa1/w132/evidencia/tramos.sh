#!/bin/bash
set -euo pipefail
base=$(cd "$(dirname "$0")" && pwd)
p=$(cd "$1" && pwd)
tmp=$(mktemp -d "$RUNNER_TEMP"/rutas.XXXX)
trap 'rm -rf "$tmp"' EXIT
cp "$base/codec.cpp" "$tmp"
cd "$tmp"
python3 - <<'PY'
from pathlib import Path
f=Path("codec.cpp")
t=f.read_text().replace('  pc.enable_boot_acceleration();','''  pc.enable_boot_acceleration();
  std::string mode=std::getenv("PRUEBA");
  Cpu::set_ether_chain_steps(std::stoul(mode));''')
t=t.replace('  const auto& d=cpu.laplace_dispatch_stats();','''  const auto& e=cpu.evolution_stats();
  std::cout<<" term="<<e.terminal_steps<<" reads="<<e.terminal_read_steps<<" probes="<<e.terminal_trials<<" saved="<<e.terminal_saved<<" subs="<<e.substitution_steps;
  const auto& d=cpu.laplace_dispatch_stats();''')
f.write_text(t)
PY
mx="$p/deps/mundo-X"
g++ -O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DREV=132 -std=c++17 -w -frounding-math -I"$mx/pc-android/native" -I"$mx/native/include" codec.cpp -pthread -lz -o bench
data="$p/tests/data/laplace_codec"
for round in 0 1 2 3 4 5 6 7 8;do
 order=(4 8 12 16 24 32 48 64)
 for b in {0..7};do
   tag=${order[$(((b+round*3)%8))]}
   printf '%s %s ' "$round" "$tag"
   PRUEBA="$tag" ./bench "$data/guest.bin" "$data/casos.bin"
 done
done
