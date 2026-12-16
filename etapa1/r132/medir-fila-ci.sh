#!/usr/bin/env bash
# The CI.dll limb row while the other processors sleep, measured on this host:
#   medir-fila-ci.sh LAB OUT [ROUNDS]
# LAB is the lab/ directory of a prepared 132.15 tree. The guest and its scalar
# oracle are the delivery's own (tests/ci_mulsub32_smp_test.cpp); this script
# only replaces its main and keeps running when translated blocks take the rows,
# so each way of building it reports time and where the rows went:
#   registro           joint register, default chaining
#   registro_devuelve  joint register, MUNDO_X_ETHER_CHAIN_CI_HANDOFF=1
#   laplace            Laplace arithmetic (what the app selects), default chaining
#   laplace_devuelve   Laplace arithmetic, MUNDO_X_ETHER_CHAIN_CI_HANDOFF=1
# SIN_BLOQUES=1 runs the first and third without translated blocks, as a reference.
set -uo pipefail
lab=$(realpath "$1"); out=$2; rounds=${3:-9}
mkdir -p "$out" "$lab/carriles"; out=$(realpath "$out")
python3 - "$lab/Prime/tests/ci_mulsub32_smp_test.cpp" "$out/medir_fila_ci.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1], encoding='utf-8').read()
def replace(old, new):
    global text
    assert text.count(old) == 1, old[:60]
    text = text.replace(old, new)
# The worker's rows take under one 8 ms dispatch on a fast host, and a dispatch
# returns at its deadline once the guest idles: twenty times the rows (the
# counter of  mov r14d,200  and the oracle's constant) and 1 ms dispatches
# give the clock something to resolve.
replace('kRows = 200,', 'kRows = 4000,')
replace('0x41,0xbe,0xc8,0x00,0x00,0x00,', '0x41,0xbe,0xa0,0x0f,0x00,0x00,')
replace('        board.run(UINT32_MAX, now + std::chrono::milliseconds(8));',
        '        if (std::getenv("SIN_BLOQUES")) board.set_ether_blocks(false);\n'
        '        board.run(UINT32_MAX, now + std::chrono::milliseconds(1));')
# The worker sets its flag two instructions before it halts (cli; hlt). With
# 1 ms dispatches a deadline can fall between them: one execution in 108 on a
# Neoverse-N2 ended one step short. Work ends when the worker has halted.
replace('return sleeping_peers ? cpu.read32(kDoneFlag) == 0 :',
        'return sleeping_peers ? cpu.read32(kDoneFlag) == 0 || !std::strcmp(board.processor_state(1), "running") :')
# The coverage requirement for parked peers is what this script measures instead.
begin = text.index('        require(board.sleeping_peer_ci_rows() > 0 && board.sleeping_peer_ci_rows() <= secondary.hits &&')
tail = '" sleeping_rows=" + std::to_string(board.sleeping_peer_ci_rows()));'
end = text.index(tail, begin) + len(tail)
text = text[:begin] + '        (void)0;' + text[end:]
begin = text.index('        const auto serial = run(false);')
tail = '        return 0;'
end = text.index(tail, begin) + len(tail)
text = text[:begin] + '''        for (const bool threaded : {false, true}) {
            const auto t = run(threaded, true, false);
            std::cout << "FILA_CI threaded=" << threaded << " blocks=" << (std::getenv("SIN_BLOQUES") ? 0 : 1)
                      << " host_ns=" << t.host_ns << " guest_steps=" << t.steps
                      << " translated_steps=" << t.translated_steps << " sleeping_rows=" << t.sleeping_rows
                      << " joint_limbs=" << t.joint_limbs << " digest=" << t.state_digest << "\\n";
        }
        return 0;''' + text[end:]
open(sys.argv[2], 'w', encoding='utf-8').write('#include <cstdlib>\n#include <cstring>\n' + text)
PY
build() {  # NAME FLAGS...
  local name=$1; shift
  (cd "$lab" && bash build.sh Prime "$out/medir_fila_ci.cpp" "carriles/fila_$name" -O2 "$@") > "$out/build-$name.txt" 2>&1 ||
    { echo "FILA_CI_BUILD_FAIL $name"; tail -5 "$out/build-$name.txt"; exit 2; }
}
build registro & build registro_devuelve -DMUNDO_X_ETHER_CHAIN_CI_HANDOFF=1 &
build laplace -DREVERSE_TEST_LAPLACE_CI=1 & build laplace_devuelve -DREVERSE_TEST_LAPLACE_CI=1 -DMUNDO_X_ETHER_CHAIN_CI_HANDOFF=1 &
wait
for name in registro registro_devuelve laplace laplace_devuelve; do
  [ -x "$lab/carriles/fila_$name" ] || { echo "FILA_CI_BUILD_FAIL $name"; tail -5 "$out/build-$name.txt"; exit 2; }
done
: > "$out/muestras.txt"
for round in $(seq 1 "$rounds"); do
  for name in registro registro_devuelve laplace laplace_devuelve; do
    "$lab/carriles/fila_$name" 2>> "$out/errores.txt" | sed "s/^/$name /" >> "$out/muestras.txt"
  done
  for name in registro laplace; do
    SIN_BLOQUES=1 "$lab/carriles/fila_$name" 2>> "$out/errores.txt" | sed "s/^/${name}_sin_bloques /" >> "$out/muestras.txt"
  done
done
python3 - "$out/muestras.txt" "$rounds" <<'PY'
import collections, statistics, sys
samples = collections.defaultdict(list)
digests = set()
for line in open(sys.argv[1], encoding='utf-8'):
    parts = line.split()
    if len(parts) < 3 or parts[1] != 'FILA_CI':
        continue
    fields = dict(part.split('=', 1) for part in parts[2:])
    samples[(parts[0], fields['threaded'])].append(fields)
    digests.add((fields['guest_steps'], fields['digest']))
rounds = int(sys.argv[2])
order = ['registro', 'registro_devuelve', 'registro_sin_bloques', 'laplace', 'laplace_devuelve', 'laplace_sin_bloques']
complete = all(len(samples[(name, threaded)]) == rounds for name in order for threaded in '01')
for threaded in '01':
    for name in order:
        rows = samples[(name, threaded)]
        if not rows:
            continue
        ms = sorted(int(row['host_ns']) / 1e6 for row in rows)
        print(f"FILA_CI_MEDIANA variante={name} hilos={threaded} ms={statistics.median(ms):.3f} "
              f"min={ms[0]:.3f} max={ms[-1]:.3f} muestras={len(ms)} "
              f"concesiones_por_ley={statistics.median(int(row['sleeping_rows']) for row in rows):.0f} "
              f"pasos_traducidos={statistics.median(int(row['translated_steps']) for row in rows):.0f} "
              f"pasos={rows[0]['guest_steps']}")
# Every build and schedule must leave the same guest state after the same work.
exact = len(digests) == 1 and complete
print(f"FILA_CI {'PASS' if exact else 'FAIL'} resultados_distintos={len(digests)} completas={int(complete)} rondas={rounds}")
sys.exit(0 if exact else 1)
PY
