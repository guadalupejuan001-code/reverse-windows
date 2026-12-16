#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p deduccion/{bin,logs}
d=deduccion
vram=(-O1 -DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)
sanitize=(-fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -fno-omit-frame-pointer)
build() {
    local name=$1
    shift
    bash build.sh Prime "../$d/src/$name.cpp" "$d/bin/$name" "$@"
}
reference() {
    local name=$1 output=$2
    shift 2
    (cd referencia && bash build.sh Prime "../../$name.cpp" "../deduccion/bin/$output" "$@")
}
capture() {
    local name=$1
    shift
    timeout 240 "$@" 2>&1 | tee "$d/logs/$name.txt"
}
build reglas -O1
capture reglas "$d/bin/reglas"
build placa -O1
for pair in "336619 96" "496487 96" "7927451 256" "437311 256" "36217 256"
do
    timeout 200 "$d/bin/placa" $pair
done | tee "$d/logs/placa.txt"
build periodo -O1
capture periodo "$d/bin/periodo"
build maquina "${vram[@]}"
capture maquina "$d/bin/maquina"
build cadena "${vram[@]}"
capture cadena "$d/bin/cadena"
reference deduccion/src/cadena antes_cadena "${vram[@]}" -DPREVIOUS
capture coste_cadena python3 -B "$d/src/coste_cadena.py"
capture holgura python3 -B "$d/src/coste_cadena.py" --wide
build espera -O1
capture espera "$d/bin/espera"
bash build.sh Prime tests/c06_motherboard_guest_test.cpp "$d/bin/board" -O1
capture board "$d/bin/board"
build coste_cpu -O1
reference deduccion/src/coste_cpu antes_cpu -O1 -DPREVIOUS
capture coste_cpu python3 -B "$d/src/coste_cpu.py"
bash build.sh Prime ../conjunta/src/equipo.cpp "$d/bin/equipo" "${vram[@]}"
reference conjunta/src/equipo anterior "${vram[@]}"
for bus in nvme ahci
do
    timeout 90 "$d/bin/equipo" "$bus" 192 757 verify
done | tee "$d/logs/equipo.txt"
capture medir python3 -B "$d/src/medir.py"
export ASAN_OPTIONS=detect_leaks=0
bash build.sh Prime ../deduccion/src/periodo.cpp "$d/bin/periodo-san" -O0 -DREVERSE_WINDOWS_QSSD_REPEAT_HASH=1 "${sanitize[@]}"
capture periodo-san "$d/bin/periodo-san"
bash build.sh Prime ../deduccion/src/reglas.cpp "$d/bin/reglas-san" -O1 "${sanitize[@]}"
capture reglas-san "$d/bin/reglas-san"
bash session.sh Prime "../$d/bin/sesion" 2>&1 | tee "$d/logs/sesion.txt"
capture confirmacion python3 -B "$d/src/repetir.py"
