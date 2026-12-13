#!/usr/bin/env bash
# Windows Reverse 118 = the 117 (Prime bbfce9a + RAM diagnostic) with RAM lanes
# always on and the renewed console. Runs after the 117 restore + identity +
# prime-ram4.patch steps. Leaves one clean commit, as the APK build requires.
# Usage: aplicar.sh FOLDER_WITH_PATCHES
set -euo pipefail
c="$1"
root="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cd "$root"
export GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com
export GIT_COMMITTER_NAME=Claude GIT_COMMITTER_EMAIL=noreply@anthropic.com
export GIT_AUTHOR_DATE=2026-12-13T12:00:00Z GIT_COMMITTER_DATE=2026-12-13T12:00:00Z
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = 4c993f90ec77b4443d66f6d26a287e78e9224024
  git apply --index "$c/mundo-118.patch"
  git -c commit.gpgsign=false commit -qm 'Carriles: RAM lanes without the control bus'
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
python3 - "$sha" <<'PY'
import json, sys
p = 'config/dependencies.lock.json'
d = json.load(open(p))
n = 0
for c in d['components']:
    if c['key'] == 'mundo_x':
        c['commit'] = sys.argv[1]; n += 1
assert n == 1
json.dump(d, open(p, 'w'), indent=2)
open(p, 'a').write('\n')
PY
git apply "$c/prime-118.patch"
grep -q 'bool ram_lanes_ = true;' src/c06_motherboard.hpp
grep -q 'bus_batch_candidate' src/c06_motherboard.hpp
grep -q 'Atajos de Windows' android/app/src/main/java/com/reversewindows/android/ConsoleDeck.java
git add -A
git -c commit.gpgsign=false commit -qm "118: RAM lanes always on and the renewed console"
test -z "$(git status --porcelain)"
echo "118 lista. Mundo X: $sha  Prime: $(git rev-parse HEAD)"
