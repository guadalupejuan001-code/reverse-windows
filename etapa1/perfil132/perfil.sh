#!/usr/bin/env bash
# Dónde se van los SEGUNDOS del anfitrión (no las instrucciones del invitado)
# mientras un sistema operativo real arranca y trabaja en el motor.
#
# perf muestrea el proceso entero, con pilas, en ventanas seguidas. Los informes
# se generan al final, para no quitarle procesador a la sonda mientras corre.
# La sonda toma su configuración del entorno (PROBE_*).
#
# Uso: perfil.sh SONDA ISO SALIDA SEGUNDOS [VENTANA_S]
set -uo pipefail
probe=$(realpath "$1"); iso=$(realpath "$2"); mkdir -p "$3"; out=$(realpath "$3")
budget=$4; window=${5:-60}
PERF=${PERF:-$(ls /usr/lib/linux-tools/*/perf 2>/dev/null | tail -1)}
test -x "$PERF" || { echo "perfil: no hay perf" >&2; exit 2; }
work=$(mktemp -d)
mkdir -p "$out/ventanas"
{
  echo "perf=$PERF"
  lscpu | grep -E "^ *(Architecture|Model name|CPU\(s\)|Thread|Core|BogoMIPS)" | sed 's/^ *//' | tr -s ' '
  echo "nproc=$(nproc)"
  # One fixed single-thread job, to compare the speed of the machines the variants land on.
  echo "calibracion_s=$(python3 -c 'import time; t = time.perf_counter(); s = sum(i * i % 7 for i in range(30000000)); print(round(time.perf_counter() - t, 2))')"
  env | grep -E '^PROBE_' | sort
} > "$out/anfitrion.txt"

# Entrada de la sonda: espera el prompt, lanza la validación entera y espera su fin.
expected=${PERFIL_ESPERADO-'root@mundo-x:'}
input=${PERFIL_ENTRADA-'echo; /usr/local/libexec/terminalx-validar; echo FIN-$((6*7))|'}
answer=${PERFIL_RESPUESTA-'FIN-42'}
args=("$iso" "$work/sesion" "$budget")
if [ -n "$expected" ]; then args+=("$expected" "$input" "$answer"); fi

now() { date +%s.%N; }
start=$(now)
"$probe" "${args[@]}" 2> "$out/motor.log" > "$work/serie.log" &
pid=$!

# utime y stime (en tics) de cada hilo: cuántos procesadores del anfitrión usa de verdad.
threads() {
  local t
  for t in /proc/"$pid"/task/*; do
    [ -r "$t/stat" ] || continue
    awk -v w="$1" -v tid="${t##*/}" '{ n = split($0, a, ") "); split(a[n], f, " "); print w, tid, f[12], f[13] }' "$t/stat" 2>/dev/null
  done
}

n=0
: > "$out/ventanas.txt"; : > "$out/hilos.txt"
while kill -0 "$pid" 2>/dev/null; do
  n=$((n + 1)); w=$(printf '%02d' "$n")
  t0=$(now); threads "$w a" >> "$out/hilos.txt"
  "$PERF" record -F 99 --call-graph fp -p "$pid" -o "$work/v$w.data" -- sleep "$window" > /dev/null 2> "$work/perf-$w.err"
  threads "$w b" >> "$out/hilos.txt"
  echo "$w $(echo "$t0 $start" | awk '{printf "%.1f", $1 - $2}') $(echo "$(now) $start" | awk '{printf "%.1f", $1 - $2}')" >> "$out/ventanas.txt"
done
wait "$pid"; rc=$?
total=$(echo "$(now) $start" | awk '{printf "%.1f", $1 - $2}')

report() { "$PERF" report -i "$1" --stdio -g none "${@:2}" 2> /dev/null | grep -v '^$' | cut -c1-240; }
for data in "$work"/v*.data; do
  [ -s "$data" ] || continue
  w=$(basename "$data" .data); w=${w#v}
  report "$data" --no-children -F overhead,sample,dso > "$out/ventanas/$w-dso.txt"
  report "$data" --no-children -F overhead,sample,dso,sym --percent-limit 0.05 > "$out/ventanas/$w-propias.txt"
  report "$data" --children -F overhead_children,overhead,sample,sym --percent-limit 1 > "$out/ventanas/$w-inclusivas.txt"
done
cat "$work"/perf-*.err 2> /dev/null | grep -v -E "^\[ perf record|^$" | sort | uniq -c | head -20 > "$out/perf-avisos.txt"

cp "$work/sesion/diagnostic.json" "$out/" 2> /dev/null
tr -d '\r' < "$work/serie.log" | tail -n 400 > "$out/serie-final.txt"
grep -a -c . "$work/serie.log" > "$out/serie-lineas.txt" 2> /dev/null
echo "PERFIL rc=$rc ventanas=$n segundos=$total" | tee -a "$out/anfitrion.txt"
grep -a -E "encontrado|respuesta|LINUX_PROBE" "$out/motor.log" | tee -a "$out/anfitrion.txt"
rm -rf "$work"
exit 0
