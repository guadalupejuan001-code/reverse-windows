#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
mkdir -p builds
if [[ "${REUSE:-0}" != 1 ]]; then
for side in A B;do
  if [ "$side" = A ];then src="$root/base"; define=-DCONTROL;else src="$root/lab/Prime"; define=-DCANDIDATE;fi
  # build.sh places its result relative to the parent of the source tree
  bash lab/build.sh "$src" "$root/bench/frontera.cpp" "$(realpath --relative-to="$src/.." "$root/builds")/micro$side" "$define"
done
fi
: >builds/repeticiones.jsonl
for n in 1 2 3 4 5 6 7 8;do
  if (( n%2 ));then order='A B';else order='B A';fi
  for side in $order;do
    taskset -c "${CPU_MICRO:-0-3}" "builds/micro$side" "${RUNS:-128}" | sed "s/^{/{\"trial\":$n,\"side\":\"$side\",/" >> builds/repeticiones.jsonl
  done
done
