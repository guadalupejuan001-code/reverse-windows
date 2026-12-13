#!/usr/bin/env bash
set -euo pipefail
# Restore the same reviewed CPU/GPU/QRAM layers, stopping before guest packaging.
TX_HEADERS_ONLY=1 bash etapa1/terminalx/ubuntu-real/restaurar.sh
pc="$GITHUB_WORKSPACE/etapa1/pc"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
git apply --index "$pc/placa.patch"
git apply --index "$pc/acpi-apic.patch"
git apply --index "$pc/smp.patch"
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = 284711885d23123805b140b153c4508157db22c9
  git apply --index "$pc/mundo-smp.patch"
  export GIT_AUTHOR_NAME='Prime PC' GIT_AUTHOR_EMAIL='prime@example.invalid' GIT_COMMITTER_NAME='Prime PC' GIT_COMMITTER_EMAIL='prime@example.invalid'
  GIT_AUTHOR_DATE=2026-12-12T18:00:00Z GIT_COMMITTER_DATE=2026-12-12T18:00:00Z \
    git -c commit.gpgsign=false commit -qm 'Laplace: guarded register-only plans outside shared bus'
  test "$(git rev-parse HEAD)" = 82441a3f0cd1ab14401b28d3f87cc818c2ff82ff
  git apply --index "$pc/mundo-circuito.patch"
  GIT_AUTHOR_DATE=2026-12-12T22:29:30-05:00 GIT_COMMITTER_DATE=2026-12-12T22:29:30-05:00 \
    git -c commit.gpgsign=false commit -qm 'Laplace: compile live register and memory circuits and align complete turns'
  test "$(git rev-parse HEAD)" = 9d0adcd32547005a51899579aeadee185babdb52
  git apply --index "$pc/mundo-publicacion.patch"
  GIT_AUTHOR_DATE=2026-12-12T22:36:00-05:00 GIT_COMMITTER_DATE=2026-12-12T22:36:00-05:00 \
    git -c commit.gpgsign=false commit -qm 'Laplace: retire only the final value of identical adjacent transactional stores'
  test "$(git rev-parse HEAD)" = fa838797cf39dd071ed7e872afa8c7a0e301172e
  git apply --index "$pc/mundo-retorno.patch"
  GIT_AUTHOR_DATE=2026-12-12T22:51:00-05:00 GIT_COMMITTER_DATE=2026-12-12T22:51:00-05:00 \
    git -c commit.gpgsign=false commit -qm 'Laplace: forward an admitted RAM word inside one ordered transaction and return at an eligible backedge'
  test "$(git rev-parse HEAD)" = bc5d6947a06242b57eadbcb14dd3db6dc79102ce
  test -z "$(git status --porcelain)"
)
git apply --index "$pc/privado.patch"
git apply --index "$pc/circuito.patch"
git apply --index "$pc/reparto.patch"
git apply --index "$pc/contabilidad.patch"
git apply --index "$pc/retorno.patch"
cp "$pc/tests/power.cpp" tests/pc_power_test.cpp
cp "$pc"/app/*.hpp src/
cp "$pc/tests/board.cpp" tests/prime_pc_board.cpp
cp "$pc"/app/*.java android/app/src/main/java/com/reversewindows/android/
mkdir -p android/app/src/main/res/drawable
cp "$pc/app/prime_pc.xml" android/app/src/main/res/drawable/
git add -A
git -c user.name='Prime PC' -c user.email='prime@example.invalid' -c commit.gpgsign=false commit -qm "Prime PC independent UEFI board"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
git rev-parse HEAD > "$RUNNER_TEMP/prime-head.txt"
