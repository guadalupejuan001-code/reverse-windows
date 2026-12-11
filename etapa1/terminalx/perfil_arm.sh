#!/bin/bash
# Perfil del anfitrión ARM64 mientras Linux corre la prueba de CPU dentro de
# Mundo X: dónde se va el tiempo (símbolos), quién llama a lo caro (pilas) y
# qué líneas de las funciones más calientes pesan (anotación).
# Uso: perfil_arm.sh SONDA ISO
set -uo pipefail
h=$1; iso=$2
sudo apt-get install -y "linux-tools-$(uname -r)" > /dev/null 2>&1 ||
  sudo apt-get install -y linux-tools-azure linux-tools-generic > /dev/null 2>&1 || true
PERF=$(ls /usr/lib/linux-tools/*/perf 2>/dev/null | tail -1)
echo "perf=$PERF"; [ -n "$PERF" ] || exit 0
sudo sysctl -w kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0 > /dev/null || true
d="$RUNNER_TEMP/perf-run"; data="$RUNNER_TEMP/perf.data"
PROBE_THREADS=off PROBE_LAPLACE=off PROBE_CORES=4 PROBE_DNS=127.0.0.1:5353 timeout 1200 "$h" "$iso" "$d" 1100 "root@mundo-x" \
  'i=0; while [ $i -lt 40000 ]; do i=$((i+1)); done; dd if=/dev/zero bs=1M count=64 of=/dev/null; md5sum /bin/busybox /bin/busybox; echo BENCH-$((6*7))|' \
  BENCH-42 > "$d.txt" 2> "$d.err" &
until grep -aq "encontrado" "$d.err" 2>/dev/null || ! kill -0 $! 2>/dev/null; do sleep 0.5; done
sleep 2
pid=$(pgrep -f "reverse_windows_linux_boot_probe $iso $d" | while read p; do
  [ "$(cat /proc/$p/comm)" != timeout ] && echo $p; done | head -1)
echo "pid=$pid"
"$PERF" record -F 499 --call-graph dwarf,16384 -p "$pid" -o "$data" -- sleep 15 2>&1 | tail -1
wait
grep -a "probe\]" "$d.err" | grep "encontrado\|respuesta" || true
r() { "$PERF" report -i "$data" --stdio --no-children "$@" 2>/dev/null | grep -v "^#" | grep -v "^$" | cut -c1-210; }
echo "=== PERF dso"; r --sort dso -g none | head -12
echo "=== PERF simbolos"; r --sort dso,symbol -g none --percent-limit 0.3 | head -80
echo "=== PERF quien llama"
r --sort symbol -g caller,0.5,callee,function,percent --max-stack 7 --percent-limit 1.2 | head -700
echo "=== PERF lineas"
# -l: the source line of each hot instruction (the build carries -g1 line tables).
"$PERF" annotate -i "$data" --stdio -l --percent-limit 2.5 2>/dev/null |
  awk '/Percent \|/ {print "---", $0} $1+0 >= 0.5 && $2 !~ /^:/ {print}' | cut -c1-200 | head -300 || true
exit 0
