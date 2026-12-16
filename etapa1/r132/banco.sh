#!/usr/bin/env bash
# The 132.15 bench (borde, lecturas, deduccion, atomicas, smp, legado, C06,
# esperas causales, ceros) on this host, ARM64 or x86.
set -uo pipefail
work=$1
cd "$work"
fails=0
run() {
  local name=$1 src=$2; shift 2
  if bash bench/unit.sh "$name" "$src" "$@" > "builds/$name.log" 2>&1; then
    echo "PASS $name $(tail -1 "builds/$name.log" | cut -c1-220)"
  else
    echo "FAIL $name"; tail -c 800 "builds/$name.log"; fails=$((fails+1))
  fi
}
mkdir -p builds
run borde "$PWD/bench/borde.cpp"
run lecturas "$PWD/bench/lecturas.cpp"
run deduccion ../deduccion/src/placa.cpp 336619 96
run atomicas "$PWD/bench/atomicas.cpp"
run smp tests/smp_memory_order_test.cpp
run legacy tests/laplace_lanes/board.cpp 4
for name in causal_wait_board_test zero_region_test c06_motherboard_guest_test; do run "$name" "tests/$name.cpp"; done
echo "BANCO_132 fails=$fails"
[ "$fails" = 0 ]
