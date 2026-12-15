#!/usr/bin/env bash
# Build feedback is local to this compiler and this source tree. Only GCC
# counters may cross between the training process and the second compilation.
set -euo pipefail
mode="$1"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cache="$RUNNER_TEMP/perfil-gcc"
log="$RUNNER_TEMP/registro"
build="$RUNNER_TEMP/host"
common="-O3 -DNDEBUG -mcpu=native"
case "$mode" in
 flags)
    mkdir -p "$cache"
    echo "$common -fprofile-generate=$cache -fprofile-update=atomic"
    exit 0 ;;
 entrenar) ;;
 *) exit 2 ;;
esac
root=$(dirname "$RUNNER_TEMP")
name=Win10_22H2_Spanish_Mexico_x64v1.iso
test -r "$root/$name"
test -d "$cache" && test -s "$build/ensayo128"
test ! -e "$RUNNER_TEMP/disco" && test ! -e "$RUNNER_TEMP/capturas"
test -z "$(find "$cache" -name '*arranque128*.gcda' -print -quit)"
cd "$RUNNER_TEMP"
sha256sum host/ensayo128 | cut -c 1-64 > "$log/generador.sha256"
cp "$log/compilador.txt" "$log/compilador-generacion.txt"
# Separate process, separate disk, no input, no restored state. Stop at
# either limit. Timed benchmark starts with a newly constructed Session.
mkdir entrenamiento
cd entrenamiento
date -u +%FT%TZ > "$log/perfil-inicio.utc"
timeout 1290 "$build/ensayo128" "$root/$name" disco capturas 1200 2700000000 > "$log/perfil.log" 2>&1 || { tail -18 "$log/perfil.log"; exit 1; }
date -u +%FT%TZ > "$log/perfil-fin.utc"
tail -2 "$log/perfil.log"
grep -Eq '^(time_limit|step_limit)$' capturas/fin
cp capturas/tiempos.csv "$log/perfil.csv"
cp capturas/fin "$log/perfil-fin.txt"
! grep -q 'libgcov profiling error' "$log/perfil.log"
find "$cache" -type f -name '*.gcda' -print0 | sort -z | xargs -0 -r sha256sum > "$log/contadores.sha256"
grep -q 'arranque128.cpp.gcda' "$log/contadores.sha256"
cd "$prime"
# Unobserved functions still receive normal optimization. Keep the guest
# floating point contract, turn budgets and interrupt checks unchanged.
cmake -S . -B "$build" -DCMAKE_CXX_FLAGS_RELEASE="$common -fprofile-use=$cache -fprofile-correction -fprofile-partial-training -Werror=coverage-mismatch"
cmake --build "$build" --target ensayo128 -j2 2>&1 | tee "$RUNNER_TEMP/uso.log"
if grep -E '(arranque128.*profile count data file not found|arranque128.*missing-profile|error:.*coverage-mismatch)' "$RUNNER_TEMP/uso.log"; then exit 1;fi
cd "$RUNNER_TEMP"
python3 - <<'CHECK'
from pathlib import Path
import json,shlex,csv
rec=Path('registro')
cmd=next(x['command'] for x in json.load(open('host/compile_commands.json')) if x['file'].endswith('/arranque128.cpp'))
assert '-fprofile-use=' in cmd and '-fprofile-generate' not in cmd
defs={t[2:].split('=',1)[0]:t[2:].split('=',1)[1] for t in shlex.split(cmd) if t.startswith('-D') and '=' in t}
assert defs==json.loads((rec/'compilacion.json').read_text())
assert int(list(csv.DictReader((rec/'perfil.csv').open()))[-1]['steps'])>0
(rec/'compilador.txt').write_text(cmd+'\n')
CHECK
sha256sum host/ensayo128 | cut -c 1-64 > "$log/binario.sha256"
test "$(cat "$log/binario.sha256")" != "$(cat "$log/generador.sha256")"
test ! -e disco && test ! -e capturas
sha256sum -c "$log/contadores.sha256" >/dev/null
echo PROFILE_READY
