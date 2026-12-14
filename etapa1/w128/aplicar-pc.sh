#!/usr/bin/env bash
# Reuse the v123 app and console. The runtime changes apply to both RAM-lane variants.
set -euo pipefail
c="$1"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com GIT_COMMITTER_NAME=Codex
export GIT_COMMITTER_EMAIL=codex@users.noreply.github.com GIT_AUTHOR_DATE=2026-12-14T12:16:00Z GIT_COMMITTER_DATE=2026-12-14T12:16:00Z
# Mundo X already carries the lanes and Laplace's decoders (etapa1/carriles).
sha=$(git -C deps/mundo-X rev-parse HEAD)
git apply -p2 "$c/../w123/windows-app.patch"
git apply "$c/../w124/guest-lanes.patch"
git apply "$c/nvme-test.patch"
python3 - <<'PY'
import json
from pathlib import Path
p = Path('config/integration-manifest.json')
d = json.loads(p.read_text())
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.18-control', version_code=128,
                         package_suffix='.alpha1.laplace.prueba12.etapa1.m128', label='Windows Reverse 128 Laplace')
p.write_text(json.dumps(d, indent=2, ensure_ascii=False) + '\n')
PY
grep -q 'android:name="com.reversewindows.android.MainActivity"' android/app/src/main/AndroidManifest.xml
grep -q 'native_machine.cpp' scripts/construir-apk.sh
grep -q 'Atajos de Windows' android/app/src/main/java/com/reversewindows/android/ConsoleDeck.java
grep -q 'verified_codec_exact_input' src/android_boot_session.hpp
grep -q 'laplace_io_window' src/c06_motherboard.hpp
grep -q 'LAPLACE_PREF, VmBootOptions.LAPLACE_ACT' android/app/src/main/java/com/reversewindows/android/MainActivity.java
grep -q 'laplace_integer_extra' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'codec_priority' src/android_boot_session.hpp
grep -q 'sized_rep_elements' src/android_boot_session.hpp
grep -q 'lane_write_limit' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'dual_limit_steps' src/android_boot_session.hpp
grep -q 'single_lane_fill' deps/mundo-X/pc-android/native/x86_cpu.hpp
grep -q 'laplace_dispatch_json' src/android_boot_session.hpp
grep -q 'try_directed_batch' src/c06_motherboard.hpp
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
grep -q 'lane_samples' src/android_boot_session.hpp
grep -q 'codec_lane_pending_' deps/mundo-X/pc-android/native/x86_laplace_codec.inc
grep -q 'BitScan' deps/mundo-X/pc-android/native/x86_ether_arm64.hpp
grep -q 'LAPLACE_CODEC_LANE_PASS' tests/laplace_codec_guest_test.cpp
git add -A
git -c commit.gpgsign=false commit -qm "Windows Reverse 128: Laplace controls operators and adjusts bus and storage turns"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
echo "128 lista. Prime $(git rev-parse HEAD)  Mundo X $sha"
