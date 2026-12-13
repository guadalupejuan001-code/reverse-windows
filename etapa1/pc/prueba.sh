#!/usr/bin/env bash
set -euo pipefail
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cmake -S "$prime" -B "$RUNNER_TEMP/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DREVERSE_WINDOWS_GLES_GUEST=ON -DREVERSE_WINDOWS_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_RAM_BUS512_BULK=ON \
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=OFF -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=OFF \
  -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=128000000 -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 \
  -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64 -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512
cmake --build "$RUNNER_TEMP/host" --parallel 3 --target prime_pc_board
mkdir -p evidencia
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1
sha256sum media/*.iso > evidencia/iso.sha256
for case in scratch vendor torito hybrid; do
    target="$RUNNER_TEMP/pc-test-$case"
    mkdir -p "evidencia/$case"
    "$RUNNER_TEMP/host/prime_pc_board" "$target" "media/$case.iso" | tee "evidencia/$case/serie.log"
    test -s "$target/post-installed.json"
    cp "$target"/*.json "evidencia/$case/"
    python3 etapa1/pc/tests/verify.py "evidencia/$case"
done
sha256sum -c evidencia/iso.sha256
g++ -std=c++17 -O2 -Wall -Wextra -Werror -I"$prime/src" etapa1/terminalx/ubuntu-real/tests/stream.cpp -lz -o "$RUNNER_TEMP/stream"
"$RUNNER_TEMP/stream" | tee evidencia/laplace-stream.log
