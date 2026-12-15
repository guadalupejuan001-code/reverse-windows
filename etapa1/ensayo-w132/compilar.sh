#!/usr/bin/env bash
set -euo pipefail
base="$PWD"
prueba="$base/$D"
bash "$PC/restaurar.sh"
bash "$C/aplicar.sh" "$base/$C" pc
bash "$W/aplicar-pc.sh" "$base/$W"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cd "$prime"
git rev-parse 'HEAD^{tree}' > "$RUNNER_TEMP/registro/prime.tree"
git -C deps/mundo-X rev-parse HEAD > "$RUNNER_TEMP/registro/mundo.sha"
manifest=fuentes.sha256
source_file="$base/$W/arranque.cpp"
if [[ "$W" == */w130 ]]; then
  manifest=fuentes-iso.sha256
  source_file="$prueba/arranque.cpp"
  test "$(git rev-parse 'HEAD^{tree}')" = 1ef2b3c9dd06cb30773e214ad806e27e2fd0a835
  test "$(git -C deps/mundo-X rev-parse HEAD)" = 3367a697c6004f575792aacc51282b30b1966b79
else
  test "$(git rev-parse 'HEAD^{tree}')" = f59dcb93a90dcdc79ac753406fe139417d65391a
  test "$(git -C deps/mundo-X rev-parse HEAD)" = e0569557dcf7497201ed57e2697fd909b2b268b6
fi
sha256sum -c "$base/$W/$manifest"
cp "$base/$W/$manifest" "$RUNNER_TEMP/registro/fuentes.sha256"
sha256sum "$source_file" | cut -c 1-64 > "$RUNNER_TEMP/registro/arranque.sha256"
PRIME_BUILD_JOBS=4 bash scripts/build_prime_tpm_dependencies.sh "$RUNNER_TEMP/tpm"
# Nuevo ejecutable de banco en la copia de compilación, sin tocar fuentes del motor.
cp "$source_file" tests/arranque128.cpp
cat >> CMakeLists.txt <<'CMAKE'

add_executable(ensayo128 tests/arranque128.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
target_compile_definitions(ensayo128 PRIVATE MUNDO_X_PC_ETHER_NEXT=1
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
target_link_libraries(ensayo128 PRIVATE reverse_windows_component_headers)
CMAKE
flags="-O3 -DNDEBUG -mcpu=native"
if [[ "$W" == */w132k ]];then flags="$(bash "$base/$W/perfil.sh" flags)";fi
cmake -S . -B "$RUNNER_TEMP/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="$flags" -DBUILD_TESTING=OFF \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DREVERSE_WINDOWS_GLES_GUEST=ON \
  -DPRIME_OPENSSL_ROOT="$RUNNER_TEMP/tpm/openssl-host-sdk" -DPRIME_LIBTPMS_ROOT="$RUNNER_TEMP/tpm/libtpms-host-sdk" \
  -DREVERSE_WINDOWS_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_RAM_BUS512_BULK=ON -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=OFF \
  -DREVERSE_WINDOWS_VRAM_BUS512_BULK=ON -DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=ON \
  -DREVERSE_WINDOWS_ETHER_BULK_RULE_READ=ON -DREVERSE_WINDOWS_ETHER_DENSE_WRITE_REUSE=ON \
  -DREVERSE_WINDOWS_QSSD_READ_EXTENTS=ON -DREVERSE_WINDOWS_QSSD_REPEAT_HASH=OFF -DREVERSE_WINDOWS_NVME_PRP_SCRATCH=ON \
  -DREVERSE_WINDOWS_GPU_CONTIGUOUS_COPY=OFF -DREVERSE_WINDOWS_GPU_RESIDENT_PRESENT=ON -DREVERSE_WINDOWS_QSSD_DIGEST8=ON \
  -DREVERSE_WINDOWS_GPU_READ_VIEW=ON -DREVERSE_WINDOWS_GPU_WRITE_VIEW=ON \
  -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=ON -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=32000000 \
  -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64 -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512
cmake --build "$RUNNER_TEMP/host" -j2 --target ensayo128
cd "$RUNNER_TEMP"
python3 - <<'PY'
import json,shlex
cmd=next(v['command'] for v in json.load(open('host/compile_commands.json')) if v['file'].endswith('/arranque128.cpp'))
assert "-mcpu=native" in cmd
open("registro/compilador.txt","w").write(cmd+"\n")
defs=dict(x[2:].split('=',1) for x in shlex.split(cmd) if x.startswith('-D') and '=' in x)
json.dump(defs,open('registro/compilacion.json','w'),indent=2)
for key in ['PRIME_HAVE_LIBTPMS','PRIME_HAVE_OPENSSL','REVERSE_WINDOWS_GLES_GUEST','REVERSE_WINDOWS_VRAM_BUS512_BULK','MUNDO_X_RAM_BUS512_BULK','REVERSE_WINDOWS_QRAM_PACKED','REVERSE_WINDOWS_QRAM_ISO_REFERENCES']:
 assert defs[key]=='1',key
assert defs['MUNDO_X_RAM_BUS_BITS']=='512'
PY
