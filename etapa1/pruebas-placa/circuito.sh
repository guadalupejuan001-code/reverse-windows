#!/usr/bin/env bash
set -euo pipefail
p=$(realpath -e "${1:?Prime restaurado}")
dir=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
g++ -std=c++17 -O1 -Wall -Wextra -Werror -pthread -fsanitize=address,undefined \
    -fno-omit-frame-pointer -fno-sanitize-recover=all -I "$p/src" -I "$p/deps/mundo-X/native/include" \
    "$dir/circuito.cpp" -o "$out/circuito"
"$out/circuito"
