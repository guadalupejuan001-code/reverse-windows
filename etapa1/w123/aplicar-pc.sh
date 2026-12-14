#!/usr/bin/env bash
# Windows Reverse 123 = 122 + the ARM64 translator keeps a block's native code
# when the same RIP, physical page and bytes are reached under another CR3
# (kernel code after every process switch), and publishes blocks through a
# writable view of an executable memory file: no mprotect per block.
# Windows Reverse 122 = 121 + the ARM64 translator runs NOT, NEG and SETcc
# natively (110 M interpreted steps in the Linux boot), checked against the
# interpreter on every condition code after NEG.
# Windows Reverse 121 = 120 (newest base, RAM lanes, Windows app, renewed
# console, Laplace answering XPRESS/LZX/LZMS) + the inspected CPU: unknown
# encodings are #UD as on a physical processor, the eight missing x87
# transcendental instructions, Intel-exact x87 corner cases, LAR, reserved
# NOPs, SSE4.1 declared, FXSAVE leaving bytes 416-511, and FS/GS-relative ALU
# sources translated by the ARM64 JIT.
# Runs after etapa1/pc/restaurar.sh and etapa1/carriles/aplicar.sh pc (lanes + decoders).
set -euo pipefail
c="$1"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
export GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com GIT_COMMITTER_NAME=Claude
export GIT_COMMITTER_EMAIL=noreply@anthropic.com GIT_AUTHOR_DATE=2026-12-13T18:00:00Z GIT_COMMITTER_DATE=2026-12-13T18:00:00Z
# Mundo X already carries the lanes and Laplace's decoders (etapa1/carriles).
sha=$(git -C deps/mundo-X rev-parse HEAD)
git apply -p2 "$c/windows-app.patch"
python3 - <<'PY'
import json
from pathlib import Path
p = Path('config/integration-manifest.json')
d = json.loads(p.read_text())
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.13-jit', version_code=123,
                         package_suffix='.alpha1.laplace.prueba12.etapa1.m123', label='Windows Reverse 123 JIT')
p.write_text(json.dumps(d, indent=2, ensure_ascii=False) + '\n')
PY
grep -q 'android:name="com.reversewindows.android.MainActivity"' android/app/src/main/AndroidManifest.xml
grep -q 'native_machine.cpp' scripts/construir-apk.sh
grep -q 'Atajos de Windows' android/app/src/main/java/com/reversewindows/android/ConsoleDeck.java
grep -q 'laplace_codec_totals' src/c06_motherboard.hpp
grep -q 'bus_batch_candidate' src/c06_motherboard.hpp
grep -q 'laplace_codec_step' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'lzms_decode' deps/mundo-X/pc-android/native/laplace_codecs.hpp
grep -q 'note_unimplemented_ud' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'x87_trigonometric' deps/mundo-X/pc-android/native/x86_x87_state.inc
grep -q 'unimplemented_ud_json' src/c06_motherboard.hpp
grep -q 'SetCondition' deps/mundo-X/pc-android/native/x86_ether_arm64.hpp
grep -q 'mapping_adoptions' deps/mundo-X/pc-android/native/x86_ether_arm64.inc
grep -q 'map_twice' deps/mundo-X/pc-android/native/x86_ether_arm64.hpp
grep -q 'rep_refusals_json' src/c06_motherboard.hpp
grep -q 'grow_page_lookup' deps/mundo-X/pc-android/native/ether_state_ram.hpp
grep -q 'entry_waits' src/c06_motherboard.hpp
git add -A
git -c commit.gpgsign=false commit -qm "Windows Reverse 123: the ARM64 translator keeps code across processes and publishes without mprotect"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
echo "123 lista. Prime $(git rev-parse HEAD)  Mundo X $sha"
