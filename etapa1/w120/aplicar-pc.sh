#!/usr/bin/env bash
# Windows Reverse 120 = 118 (newest base, RAM lanes, Windows app, renewed
# console) + Laplace answering the decoders of a real PC (XPRESS Huffman, LZX).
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
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.10-lzms', version_code=120,
                         package_suffix='.alpha1.laplace.prueba12.etapa1.m120', label='Windows Reverse 120 LZMS')
p.write_text(json.dumps(d, indent=2, ensure_ascii=False) + '\n')
PY
grep -q 'android:name="com.reversewindows.android.MainActivity"' android/app/src/main/AndroidManifest.xml
grep -q 'native_machine.cpp' scripts/construir-apk.sh
grep -q 'Atajos de Windows' android/app/src/main/java/com/reversewindows/android/ConsoleDeck.java
grep -q 'laplace_codec_totals' src/c06_motherboard.hpp
grep -q 'bus_batch_candidate' src/c06_motherboard.hpp
grep -q 'laplace_codec_step' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'lzms_decode' deps/mundo-X/pc-android/native/laplace_codecs.hpp
git add -A
git -c commit.gpgsign=false commit -qm "Windows Reverse 120: Laplace answers the decoders of a real PC (XPRESS, LZX, LZMS)"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
echo "120 lista. Prime $(git rev-parse HEAD)  Mundo X $sha"
