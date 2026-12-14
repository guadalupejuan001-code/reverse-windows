#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mx="$1/deps/mundo-X/pc-android/native"
g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/../w126/director_test.cpp" -o "$RUNNER_TEMP/director_test" -pthread -lz
"$RUNNER_TEMP/director_test"

g++ -O2 -DMUNDO_X_PC_STATE_RAM=1 -std=c++17 -w -frounding-math -I"$mx" -I"$mx/../../native/include" \
  "$here/rep_qram.cpp" -o "$RUNNER_TEMP/rep_qram" -pthread -lz
"$RUNNER_TEMP/rep_qram"

# Compare the previous director with the bounded one. Use a disposable
# snapshot of the sources. The build checkout and APK stay untouched.
dir="$here/../carriles/director"
tmp=$(mktemp -d "$RUNNER_TEMP/wim.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
git -C "$1/deps/mundo-X" archive HEAD | tar -x -C "$tmp"
dir=$(realpath "$dir")
(cd "$tmp" && git apply -R "$dir/rep-qram.patch" && git apply -R "$dir/limites.patch" "$dir/memoria-pc.patch")
for rev in 125 127; do
  root="$tmp"
  if [[ $rev == 127 ]]; then root="$1/deps/mundo-X"; fi
  g++ -O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DREV="$rev" -std=c++17 -w -frounding-math \
    -I"$root/pc-android/native" -I"$root/native/include" "$here/../w126/wim_test.cpp" -o "$tmp/test-$rev" -pthread -lz
done
data="$1/tests/data/laplace_codec"
for rev in 125 127 125 127 127 125 125 127; do
  "$tmp/test-$rev" "$data/guest.bin" "$data/casos.bin"
done
