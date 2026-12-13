#!/usr/bin/env bash
set -euo pipefail
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
# Use the same sources and build switches for all scheduling policies.
cp "$PC/tests/host.cpp" "$prime/tests/prime_pc_hosts.cpp"
cat >> "$prime/CMakeLists.txt" <<'CMAKE'

add_executable(prime_pc_hosts tests/prime_pc_hosts.cpp
  qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
  "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
  "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
target_compile_definitions(prime_pc_hosts PRIVATE MUNDO_X_PC_ETHER_NEXT=1
  REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1 REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)
target_compile_options(prime_pc_hosts PRIVATE -frounding-math)
target_link_libraries(prime_pc_hosts PRIVATE reverse_windows_component_headers)
CMAKE
cmake -S "$prime" -B "$RUNNER_TEMP/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DREVERSE_WINDOWS_GLES_GUEST=ON -DREVERSE_WINDOWS_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_RAM_BUS512_BULK=ON \
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=OFF -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=OFF \
  -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=128000000 -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 \
  -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64 -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512
cmake --build "$RUNNER_TEMP/host" --parallel 2 --target prime_pc_board prime_pc_hosts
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
mkdir -p evidencia/tablas evidencia/hilos
cp "$RUNNER_TEMP/pc-test-vendor/acpi.bin" evidencia/vendor/
python3 "$PC/tests/tablas.py" evidencia/vendor evidencia/tablas | tee evidencia/tablas/validacion.txt
(
  cd evidencia/tablas
  iasl -d DSDT.aml 2>&1 | tee acpica.txt
  iasl -p copia DSDT.dsl 2>&1 | tee -a acpica.txt
  test -s copia.aml
  acpiexec -b 'evaluate \_S5' DSDT.aml 2>&1 | tee evaluacion.txt
  grep -qi 'Package.*4 Elements' evaluacion.txt
  test "$(grep -ic 'Integer.*0000000000000005' evaluacion.txt)" = 2
)
"$RUNNER_TEMP/host/prime_pc_hosts" "$RUNNER_TEMP/pc-hosts" media/smp.iso 9 | tee evidencia/hilos/tiempo.log
cp "$RUNNER_TEMP/pc-hosts/"*.json evidencia/hilos/
python3 "$PC/tests/hosts.py" evidencia/hilos 9
mkdir -p evidencia/ram
"$RUNNER_TEMP/host/prime_pc_hosts" "$RUNNER_TEMP/pc-ram" media/ram.iso 9 | tee evidencia/ram/tiempo.log
cp "$RUNNER_TEMP/pc-ram/"*.json evidencia/ram/
python3 "$PC/tests/hosts.py" evidencia/ram 9 ram
sha256sum -c evidencia/iso.sha256
g++ -std=c++17 -O2 -Wall -Wextra -Werror -I"$prime/src" etapa1/terminalx/ubuntu-real/tests/stream.cpp -lz -o "$RUNNER_TEMP/stream"
"$RUNNER_TEMP/stream" | tee evidencia/laplace-stream.log
