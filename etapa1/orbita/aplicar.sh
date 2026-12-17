#!/usr/bin/env bash
# Monta sobre el árbol restaurado de Salto 1.0 todo lo que va siempre activo:
# Q3 y Salto encendidos, el censo de bucles y el traductor Órbita.
# Uso: aplicar.sh <carpeta Q3-Salto-1 ya restaurada con preparar.py>
set -euo pipefail
etapa=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
prime="$1/Prime"
mundo_x="$prime/deps/mundo-X"

sellar() {  # repositorio, fecha, mensaje: identidad y fecha fijas para que la revisión sea reproducible
  GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com GIT_COMMITTER_NAME=Claude \
  GIT_COMMITTER_EMAIL=noreply@anthropic.com GIT_AUTHOR_DATE="$2" GIT_COMMITTER_DATE="$2" \
    git -C "$1" -c commit.gpgsign=false commit -qm "$3"
}

anterior=$(git -C "$mundo_x" rev-parse HEAD)
git -C "$mundo_x" apply --index "$etapa/salto1/censo-mundo-x.patch"
sellar "$mundo_x" 2026-12-17T09:00:00Z 'Censo de bucles interpretados: qué aristas hacia atrás no resuelve ninguna ley'
git -C "$mundo_x" apply --index "$etapa/orbita/orbita-mundo-x.patch"
sellar "$mundo_x" 2026-12-18T02:00:00Z 'Órbita 2: bucles y trayectorias x86-64 a ARM64 (pila, RET, saltos indirectos, FS/GS)'
mundo=$(git -C "$mundo_x" rev-parse HEAD)

cd "$prime"
git apply --index "$etapa/salto1/siempre-activo.patch"
sed -i "s/$anterior/$mundo/" config/dependencies.lock.json
grep -q "$mundo" config/dependencies.lock.json
git apply "$etapa/salto1/censo-prime.patch"
git apply "$etapa/orbita/orbita-prime.patch"
git apply "$etapa/orbita/orbita-sonda.patch"
grep -q 'machine->enable_quantum_x86(true);' android/app/src/main/cpp/native_machine.cpp
grep -q 'loop_census' src/android_boot_session.hpp
grep -q 'orbita_totals' src/android_boot_session.hpp
grep -q 'trace_steps' src/android_boot_session.hpp
grep -q 'try_orbita_trace' deps/mundo-X/pc-android/native/x86_cpu.hpp
python3 -B scripts/verify_deps.py >/dev/null
git add -A
sellar "$prime" 2026-12-17T21:00:00Z 'Salto 1 con Q3 siempre activo, censo de bucles y Órbita'
echo "$mundo"
