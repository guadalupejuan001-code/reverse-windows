#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
iso=${1:?ruta ISO}
nombre=${2:-prueba}
limite=${3:-7200}
pasos=${4:-15000000000}
mkdir -p corridas
dest=corridas/"$nombre"
mkdir "$dest"
test "$(stat -c %s "$iso")" = 5827438592
echo "bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492  $iso" | sha256sum -c -
sha256sum builds/A/run builds/"${CANDIDATA:-B}"/run > "$dest/ejecutables.sha256"
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 OMP_THREAD_LIMIT=1 LP_NUM_THREADS=1
run_one(){
  local exe=$2
  if [ "$2" = B ]; then exe=${CANDIDATA:-B}; fi
  taskset -c "$1" "builds/$exe/run" "$iso" "$dest/disco$2" "$dest/$2" "$limite" "$pasos" >"$dest/$2.log" 2>&1
}
run_one "${CPU_A:-0-3}" A & a=$!
run_one "${CPU_B:-4-7}" B & b=$!
sa=0; sb=0
wait "$a" || sa=$?
wait "$b" || sb=$?
echo "A=$sa B=$sb"
tail -n 3 "$dest/"{A,B}.log
exit $((sa||sb))
