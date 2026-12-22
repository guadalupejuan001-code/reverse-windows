#!/bin/bash
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
cd "$B/../Prime"
source "$B/flags"
source "$B/reloj-flags"
for name; do
 g++ "${common[@]}" "${boot[@]}" "${clock_flags[@]}" -Itests -O0 -g0 "tests/$name.cpp" "$B"/obj/*.o -lz -ldl -o "$B/$name"
 "$B/$name"
done
