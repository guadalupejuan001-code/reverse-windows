#!/usr/bin/env bash
# Windows Reverse 118 on the newest base: Prime PC 10 (Terminal-X devices,
# Laplace circuits, private laws, Mundo X bc5d694) with RAM lanes, turned back
# into the Windows app (MainActivity, VmService, its JNI) with the renewed console.
# Runs after etapa1/pc/restaurar.sh and etapa1/carriles/aplicar.sh pc.
set -euo pipefail
c="$1"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
git apply -p2 "$c/windows-app.patch"
python3 - <<'PY'
import json
from pathlib import Path
p = Path('config/integration-manifest.json')
d = json.loads(p.read_text())
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.8-carriles', version_code=118,
                         package_suffix='.alpha1.laplace.prueba12.etapa1.m118', label='Windows Reverse 118 Carriles')
p.write_text(json.dumps(d, indent=2, ensure_ascii=False) + '\n')
PY
grep -q 'android:name="com.reversewindows.android.MainActivity"' android/app/src/main/AndroidManifest.xml
grep -q 'native_machine.cpp' android/app/src/main/cpp/CMakeLists.txt
grep -q 'Atajos de Windows' android/app/src/main/java/com/reversewindows/android/ConsoleDeck.java
grep -q 'ready_for_windows10_install' src/android_boot_session.hpp
grep -q "native_machine.cpp" scripts/construir-apk.sh
grep -q 'bus_batch_candidate' src/c06_motherboard.hpp
git add -A
GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com GIT_COMMITTER_NAME=Claude \
GIT_COMMITTER_EMAIL=noreply@anthropic.com GIT_AUTHOR_DATE=2026-12-13T12:00:00Z GIT_COMMITTER_DATE=2026-12-13T12:00:00Z \
  git -c commit.gpgsign=false commit -qm "Windows Reverse 118: the Windows app on the newest base, renewed console"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
echo "118 lista. Prime $(git rev-parse HEAD)  Mundo X $(git -C deps/mundo-X rev-parse HEAD)"
