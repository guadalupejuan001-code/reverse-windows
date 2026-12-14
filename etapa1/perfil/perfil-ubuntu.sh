#!/bin/bash
# Los ojos de Laplace: dónde se van los SEGUNDOS (no las instrucciones) mientras
# Ubuntu arranca y se valida entero con 16 CPU en hilos y carriles, en un ARM64
# real. perf muestrea la sonda en tres ventanas (arranque, escritorio, pruebas).
# Uso: perfil-ubuntu.sh PRUEBA_SH SALIDA
set -uo pipefail
prueba=$1; out=$2
mkdir -p "$out"
sudo apt-get install -y "linux-tools-$(uname -r)" > /dev/null 2>&1 ||
  sudo apt-get install -y linux-tools-azure linux-tools-generic > /dev/null 2>&1 || true
PERF=$(ls /usr/lib/linux-tools/*/perf 2>/dev/null | tail -1)
echo "perf=$PERF" | tee "$out/perfil.txt"
sudo sysctl -w kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0 > /dev/null || true
start=$(date +%s)
bash "$prueba" > "$out/prueba.out" 2>&1 &
job=$!
pid=""
until [ -n "$pid" ] || ! kill -0 $job 2>/dev/null; do
  sleep 2
  pid=$(pgrep -f "reverse_windows_linux_boot_probe_ubuntu iso/ubuntu.iso" | while read p; do
    [ "$(cat /proc/$p/comm 2>/dev/null)" != timeout ] && echo $p; done | head -1)
done
echo "pid=$pid arranco_en=$(( $(date +%s) - start ))s" | tee -a "$out/perfil.txt"
r() { "$PERF" report -i "$1" --stdio --no-children "${@:2}" 2>/dev/null | grep -v "^#" | grep -v "^$" | cut -c1-200; }
n=0
for wait_s in 90 420 420; do
  sleep $wait_s
  kill -0 "$pid" 2>/dev/null || break
  n=$((n+1)); data="$out/ventana$n.data"
  t=$(( $(date +%s) - start ))
  "$PERF" record -F 199 -p "$pid" -o "$data" -- sleep 60 > /dev/null 2>&1
  {
    echo "=== VENTANA $n (segundo $t, 60 s)"
    echo "--- por biblioteca (el JIT aparece como memoria anónima)"; r "$data" --sort dso | head -12
    echo "--- por función"; r "$data" --sort dso,symbol --percent-limit 0.4 | head -70
  } >> "$out/perfil.txt"
  if [ $n = 2 ]; then
    "$PERF" record -F 99 --call-graph fp -p "$pid" -o "$out/pilas.data" -- sleep 20 > /dev/null 2>&1
    { echo "=== QUIEN LLAMA (ventana 2)"; r "$out/pilas.data" --sort symbol -g caller,0.5,callee,function,percent --max-stack 6 --percent-limit 2 | head -400; } >> "$out/perfil.txt"
  fi
done
wait $job; rc=$?
echo "prueba_rc=$rc segundos=$(( $(date +%s) - start ))" | tee -a "$out/perfil.txt"
grep -a "despues del prompt" "$out/prueba.out" | tail -1 | tee -a "$out/perfil.txt"
tail -200 "$out/prueba.out" > "$out/prueba-final.txt"; rm -f "$out/prueba.out" "$out"/*.data
exit 0
