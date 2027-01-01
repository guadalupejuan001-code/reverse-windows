#!/usr/bin/env bash
set -euo pipefail
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cmake -S "$prime" -B "$RUNNER_TEMP/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DREVERSE_WINDOWS_GLES_GUEST=ON -DREVERSE_WINDOWS_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_RAM_BUS512_BULK=ON \
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=OFF -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=ON \
  -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=128000000 -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 \
  -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64 -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=4096
cmake --build "$RUNNER_TEMP/host" --parallel 3 --target reverse_windows_linux_boot_probe_ubuntu
export PROBE_CORES=8 PROBE_THREADS=off PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether
export PROBE_CMDLINE='initrd=\initrd quiet console=ttyS0,115200 video=efifb:1280x720 txfresh'
mkdir -p evidencia
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1
cmd='echo; /usr/local/libexec/terminalx-validar; echo FIN-$((6*7))|'
timeout 16200 "$RUNNER_TEMP/host/reverse_windows_linux_boot_probe_ubuntu" iso/ubuntu.iso "$RUNNER_TEMP/prueba" 16100 \
  'root@mundo-x:' "$cmd" FIN-42 2> >(tee evidencia/motor.log >&2) | tee evidencia/serie.log
grep -aEq '^6\.8\..*-generic' evidencia/serie.log
grep -aEq '^ID=ubuntu' evidencia/serie.log
grep -aEq '^systemd[[:space:]]*$' evidencia/serie.log
grep -aEq '^TX_DISK /dev/nvme0n1 ext4' evidencia/serie.log
grep -aEq '^TX_PRUEBAS_OK' evidencia/serie.log
grep -aEq '^TX_C08_PASS depth=1 repeated=1 changed=1 rejects=4 ' evidencia/serie.log
grep -aEq '0x1b36:0xc083 +prime_c08' evidencia/serie.log
grep -aEq '^TX_QRAM_PASS .*above_4GiB=[1-9]' evidencia/serie.log
grep -aEq '^TX_VCPU_PASS mask=ffff ' evidencia/serie.log
grep -aEq '^TX_FRAME_END' evidencia/serie.log
grep -aEq '^TX_PYTHON_PASS ' evidencia/serie.log
grep -aEq '^TX_C_TOOLCHAIN_PASS' evidencia/serie.log
grep -aEq '^TX_GZIP_PASS' evidencia/serie.log
grep -aEq '^OK-22' evidencia/serie.log
grep -aEq '^CPU en línea  0-15[[:space:]]*$' evidencia/serie.log
grep -aEq '^MemTotal: +6[0-4][.]' evidencia/serie.log
grep -aEq '^root L ' evidencia/serie.log
grep -aEq '^running[[:space:]]*$' evidencia/serie.log
grep -aEq 'inet 10[.]0[.]2[.]15/' evidencia/serie.log
python3 -B "$TX/tests/almacenamiento.py"
python3 -B "$TX/validar.py" "$RUNNER_TEMP/prueba/diagnostic.json"
g++ -O1 -std=c++17 -pthread -I"$prime/src" -I"$prime/deps/mundo-X/pc-android/native" -I"$prime/deps/mundo-X/native/include" -I"$prime/deps/Virtual-qSSD-/include" -I"$prime/deps/GPU-VIRTUAL/include" "$TX/tests/persistencia.cpp" -lz -o "$RUNNER_TEMP/persistencia"
"$RUNNER_TEMP/persistencia" "$RUNNER_TEMP/prueba/qssd.rqvd" prueba-64-16 | tee evidencia/persistencia.txt
