#!/usr/bin/env bash
# Lanes fuzz campaign against one prepared 132.15 tree: SECONDS_BUDGET FIRST_SEED.
# Builds etapa1/r132/fuzz_lanes.cpp with the bench flags and rotates modes.
set -uo pipefail
lab=$1; budget=${2:-1200}; seed=${3:-1000}; out=${4:-fuzz}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
(cd "$lab" && bash build.sh Prime "$here/fuzz_lanes.cpp" carriles/fuzz_lanes -O2) || exit 2
end=$(( $(date +%s) + budget ))
fails=0
# Register XCHG must stay on the RAM lane, with and without translated blocks on every processor.
for m in xchg xchgjit; do
  "$lab/carriles/fuzz_lanes" "$m" > "$out/$m.out" 2> "$out/$m.err"
  rc=$?
  echo "$m rc=$rc $(tail -1 "$out/$m.out" | cut -c1-200)"
  [ "$rc" = 0 ] || { fails=$((fails+1)); cat "$out/$m.out" "$out/$m.err" | head -8; }
done
while [ "$(date +%s)" -lt "$end" ]; do
  for m in law2 frontier2 fill board2 boardjit2 law frontier board boardjit; do
    n=300; case "$m" in board*) n=40;; esac
    "$lab/carriles/fuzz_lanes" "$m" "$seed" "$n" > "$out/$m-$seed.out" 2> "$out/$m-$seed.err"
    rc=$?
    echo "$m seed=$seed rc=$rc $(tail -1 "$out/$m-$seed.out" | cut -c1-200)"
    [ "$rc" = 0 ] || { fails=$((fails+1)); head -5 "$out/$m-$seed.err"; }
    seed=$((seed+1))
    [ "$(date +%s)" -lt "$end" ] || break
  done
done
echo "FUZZ_CAMPAIGN fails=$fails"
[ "$fails" = 0 ]
