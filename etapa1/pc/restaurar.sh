#!/usr/bin/env bash
set -euo pipefail
# Restore the same reviewed CPU/GPU/QRAM layers, stopping before guest packaging.
TX_HEADERS_ONLY=1 bash etapa1/terminalx/ubuntu-real/restaurar.sh
pc="$GITHUB_WORKSPACE/etapa1/pc"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
git apply --index "$pc/placa.patch"
git apply --index "$pc/acpi-apic.patch"
git apply --index "$pc/smp.patch"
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
