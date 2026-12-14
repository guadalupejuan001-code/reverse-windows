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

g++ -O2 -Wall -Wextra -std=c++17 -pthread -I"$1/src" "$here/medio_test.cpp" -o "$RUNNER_TEMP/wim_media"
"$RUNNER_TEMP/wim_media"
fixture=$(mktemp -d "$RUNNER_TEMP/entrada.XXXXXXXX")
trap 'rm -rf "$fixture"' EXIT
cp -R "$mx/." "$fixture"
python3 "$here/fixture.py" "$fixture"
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$fixture" -I"$mx" -I"$mx/../../native/include" \
  "$here/wim_test.cpp" -o "$RUNNER_TEMP/wim_entry" -pthread -lz
"$RUNNER_TEMP/wim_entry" "$fixture/wim-guest.bin"
rm -rf "$fixture"
trap - EXIT
# Compare the current and previous controllers. Use a disposable
# snapshot of the sources. The build checkout and APK stay untouched.
tmp=$(mktemp -d "$RUNNER_TEMP/wim.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
git -C "$1/deps/mundo-X" archive HEAD | tar -x -C "$tmp"
(cd "$tmp" && git apply -R "$here/cpu.patch")
for rev in 128 129; do
  root="$tmp"
  if [[ $rev == 129 ]]; then root="$1/deps/mundo-X"; fi
  g++ -O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DREV="$rev" -std=c++17 -w -frounding-math \
    -I"$root/pc-android/native" -I"$root/native/include" "$here/../w126/wim_test.cpp" -o "$tmp/test-$rev" -pthread -lz
done
data="$1/tests/data/laplace_codec"
for rev in 128 129 128 129 129 128 128 129; do
  "$tmp/test-$rev" "$data/guest.bin" "$data/casos.bin"
done
