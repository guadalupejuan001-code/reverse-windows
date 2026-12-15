#!/usr/bin/env bash
# Benchmark the verified WIM fixture in a separate directory.
set -euo pipefail
P=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
data="$P/tests/data/laplace_codec"
tmp=$(mktemp -d "${RUNNER_TEMP:-/tmp}/codec132.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir original
git -C "$P/deps/mundo-X" archive 3367a697c6004f575792aacc51282b30b1966b79 | tar -x -C original
build() {
  g++ -O3 -DNDEBUG -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -DREV="$1" -std=c++17 -w \
     -frounding-math -I"$2/pc-android/native" -I"$2/native/include" "$here/codec.cpp" -o "bench-$1" -pthread -lz
}
build 130 "$tmp/original"
mkdir previous
git -C "$P/deps/mundo-X" archive c46e9ea2f8b36b0210e58862353d42faf1da2aed | tar -x -C previous
build 131 "$tmp/previous"
build 132 "$P/deps/mundo-X"
unset NO_SERIES WITHOUT_NET
for order in "A B C A B C B C A C A B A C B C B A B A C" \
             "C A B C B A A B C B C A B A C A C B C A B" \
             "B C A B A C A B C C A B C B A B C A A C B"; do
  for p in $order; do
    printf '%s ' "$p"
    case "$p" in
      A) ./bench-130 "$data/guest.bin" "$data/casos.bin";;
      B) ./bench-131 "$data/guest.bin" "$data/casos.bin";;
      C) ./bench-132 "$data/guest.bin" "$data/casos.bin";;
    esac
  done
done
