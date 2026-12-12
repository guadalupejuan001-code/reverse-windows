#!/usr/bin/env bash
set -euo pipefail
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cmake -S "$prime" -B "$RUNNER_TEMP/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DREVERSE_WINDOWS_GLES_GUEST=OFF -DREVERSE_WINDOWS_RAM_BUS_BITS=512 -DREVERSE_WINDOWS_RAM_BUS512_BULK=ON \
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=OFF -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=ON \
  -DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=32000000 -DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512 \
  -DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64 -DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512
cmake --build "$RUNNER_TEMP/host" --parallel 3 --target reverse_windows_linux_boot_probe_ubuntu
export PROBE_CORES=8 PROBE_THREADS=off PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether
export PROBE_CMDLINE='initrd=\initrd console=tty0 console=ttyS0,115200 video=efifb:1280x720 txfresh'
mkdir -p evidencia
cmd='echo; uname -r; cat /etc/os-release; cat /proc/1/comm; timeout 200 systemctl is-system-running --wait; maquina; ip -4 addr; systemctl --failed --no-pager; passwd -S root; laplace-gzip --laplace && gzip -c /etc/os-release > /tmp/t.gz && gzip -dc /tmp/t.gz > /tmp/o && cmp /etc/os-release /tmp/o && echo OK-$((2*11)); echo TX-$((7*6)) > /root/tx-prueba; sync; cat /root/tx-prueba|'
timeout 16200 "$RUNNER_TEMP/host/reverse_windows_linux_boot_probe_ubuntu" iso/ubuntu.iso "$RUNNER_TEMP/prueba" 16100 \
  'root@mundo-x:' "$cmd" TX-42 2> >(tee evidencia/motor.log >&2) | tee evidencia/serie.log
grep -aEq '^6\.8\..*-generic' evidencia/serie.log
grep -aEq '^ID=ubuntu' evidencia/serie.log
grep -aEq '^systemd[[:space:]]*$' evidencia/serie.log
grep -aEq '^TX_DISK /dev/nvme0n1 ext4' evidencia/serie.log
grep -aEq '^TX-42' evidencia/serie.log
grep -aEq '^OK-22' evidencia/serie.log
grep -aEq '^CPU en línea  0-15[[:space:]]*$' evidencia/serie.log
grep -aEq '^MemTotal: +6[0-4][.]' evidencia/serie.log
grep -aEq '^root L ' evidencia/serie.log
grep -aEq '^running[[:space:]]*$' evidencia/serie.log
grep -aEq 'inet 10[.]0[.]2[.]15/' evidencia/serie.log
python3 - "$RUNNER_TEMP/prueba/diagnostic.json" <<'PY'
import json,sys
d=json.load(open(sys.argv[1]))
r=d['ram_profile']
c=d['cpu_topology']
assert r['usable_bytes']==64*2**30 and r['memory_backend']=='qram-seeded' and r['field_seeded'] and r['field_writes']
assert r['ram_bus_width_bits']==512 and r['spill_mode']=='disabled'
assert c['started']==c['logical_processors']==16
assert d['qssd_nvme']['ready'] and d['qssd_nvme']['errors']==0
assert d['laplace']['mode']=='act'
assert d['laplace_stream']['gzip_ok']>0 and d['laplace_stream']['gunzip_ok']>0
print('UBUNTU_LAPLACE_PASS',d['laplace_stream'],d['laplace_periodic'])
PY
