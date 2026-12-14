#!/usr/bin/env bash
set -euo pipefail
ref=$(realpath "$1")
here=$(cd "$(dirname "$0")" && pwd)
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
temp=$(mktemp -d "$RUNNER_TEMP/comparar.XXXXXXXX")
trap 'rm -rf "$temp"' EXIT
cd "$temp"
git apply --include=pc-android/native/laplace_codecs.hpp "$ref"
# Only the independent v123 header goes into the comparison executable.
sed 's/laplace_codecs/reference_codecs/g' pc-android/native/laplace_codecs.hpp > codec-ref.hpp
g++ -O3 -DNDEBUG -std=c++17 -I. -I"$prime/deps/mundo-X/pc-android/native" "$here/codec_comparison.cpp" -o comparar
./comparar "$prime/tests/data/laplace_codec/casos.bin"
