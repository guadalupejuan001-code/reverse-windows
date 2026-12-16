#!/usr/bin/env bash
# Run one single-file test of a prepared 132.15 tree many times on this host:
#   repetir-prueba.sh LAB OUT TEST_SOURCE TIMES [FLAGS...]
# Tests whose outcome depends on how the host schedules threads fail now and
# then. This counts how often and keeps what each failure said. It reports and
# returns 0: the number is the result.
set -uo pipefail
lab=$(realpath "$1"); out=$2; source=$3; times=$4; shift 4
name=$(basename "$source" .cpp)
mkdir -p "$out" "$lab/carriles"; out=$(realpath "$out")
(cd "$lab" && bash build.sh Prime "$source" "carriles/rep_$name" -O2 "$@") > "$out/build-$name.txt" 2>&1 ||
  { echo "REPETIR $name BUILD_FAIL"; tail -5 "$out/build-$name.txt"; exit 0; }
fails=0; skipped=0
: > "$out/fallas-$name.txt"
start=$(date +%s)
for i in $(seq 1 "$times"); do
  timeout 300 "$lab/carriles/rep_$name" > "$out/salida-$name.txt" 2>&1
  rc=$?
  if [ "$rc" = 77 ]; then skipped=$((skipped+1));
  elif [ "$rc" != 0 ]; then
    fails=$((fails+1))
    echo "vez=$i rc=$rc $(tail -1 "$out/salida-$name.txt" | cut -c1-700)" >> "$out/fallas-$name.txt"
  fi
done
echo "REPETIR $name veces=$times fallas=$fails no_aplica=$skipped segundos=$(( $(date +%s) - start ))"
# One line per distinct message, with its count.
sed -E 's/^vez=[0-9]+ //; s/[0-9]{4,}/N/g' "$out/fallas-$name.txt" | sort | uniq -c | sort -rn | head -6 | cut -c1-600
exit 0
