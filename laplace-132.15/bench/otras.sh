#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
for name in causal_wait_board_test zero_region_test c06_motherboard_guest_test ;do
  bash bench/unit.sh "$name" "tests/$name.cpp" >builds/"$name".log 2>&1 || { tail -c 500 builds/"$name".log; exit 1; }
  tail -c 240 builds/"$name".log
done
