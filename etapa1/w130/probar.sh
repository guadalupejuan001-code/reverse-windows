#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mx="$1/deps/mundo-X/pc-android/native"
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/../w126/director_test.cpp" -o "$RUNNER_TEMP/director_test" -pthread -lz
"$RUNNER_TEMP/director_test"

g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/../w127/rep_qram.cpp" -o "$RUNNER_TEMP/rep_qram" -pthread -lz
"$RUNNER_TEMP/rep_qram"

g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/../w128/gobierno_test.cpp" -o "$RUNNER_TEMP/control_test" -pthread -lz
"$RUNNER_TEMP/control_test"

g++ -O2 -Wall -Wextra -std=c++17 -pthread -I"$1/src" "$here/../w129/medio_test.cpp" -o "$RUNNER_TEMP/wim_media"
"$RUNNER_TEMP/wim_media"
fixture=$(mktemp -d "$RUNNER_TEMP/entrada.XXXXXXXX")
trap 'rm -rf "$fixture"' EXIT
cp -R "$mx/." "$fixture"
python3 "$here/../w129/fixture.py" "$fixture"
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$fixture" -I"$mx" -I"$mx/../../native/include" \
  "$here/../w129/wim_test.cpp" -o "$RUNNER_TEMP/wim_entry" -pthread -lz
"$RUNNER_TEMP/wim_entry" "$fixture/wim-guest.bin"
rm -rf "$fixture"
trap - EXIT
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/series_test.cpp" -o "$RUNNER_TEMP/series_test" -pthread -lz
"$RUNNER_TEMP/series_test"
# Compare the same 216-call synthetic guest on all three versions on this runner.
tmp=$(mktemp -d "$RUNNER_TEMP/wim.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/128" "$tmp/129"
git -C "$1/deps/mundo-X" archive d16be47d49162bdb553ec3dca5787e28137716c8 | tar -x -C "$tmp/129"
cp -a "$tmp/129/." "$tmp/128/"
(cd "$tmp/128" && git apply -R "$here/../w129/cpu.patch")
for rev in 128 129 130; do
  root="$tmp/$rev"
  if [[ $rev == 130 ]]; then root="$1/deps/mundo-X"; fi
  g++ -O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DREV="$rev" -std=c++17 -w -frounding-math \
    -I"$root/pc-android/native" -I"$root/native/include" "$here/../w126/wim_test.cpp" -o "$tmp/test-$rev" -pthread -lz
done
data="$1/tests/data/laplace_codec"
# One warm-up and all six permutations, balancing the position of every build.
for rev in 128 129 130  128 129 130  129 130 128  130 128 129  128 130 129  130 129 128  129 128 130; do
  "$tmp/test-$rev" "$data/guest.bin" "$data/casos.bin"
done
