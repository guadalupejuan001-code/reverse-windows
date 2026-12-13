#!/usr/bin/env bash
# Carriles on top of Prime PC 10 (restored by etapa1/pc/restaurar.sh).
# Usage: aplicar.sh FOLDER_WITH_PATCHES
set -euo pipefail
c="$1"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cd "$prime"
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = bc5d6947a06242b57eadbcb14dd3db6dc79102ce
  git apply --index "$c/mundo-carriles.patch"
  export GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com
  export GIT_COMMITTER_NAME=Claude GIT_COMMITTER_EMAIL=noreply@anthropic.com
  GIT_AUTHOR_DATE=2026-12-13T06:00:00Z GIT_COMMITTER_DATE=2026-12-13T06:00:00Z \
    git -c commit.gpgsign=false commit -qm 'Carriles: RAM lanes without the control bus'
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
python3 - "$sha" <<'PY'
import json, sys
p = 'config/dependencies.lock.json'
d = json.load(open(p))
for c in d['components']:
    if c['key'] == 'mundo_x':
        c['commit'] = sys.argv[1]
json.dump(d, open(p, 'w'), indent=2)
open(p, 'a').write('\n')
PY
git apply "$c/prime-carriles.patch"
echo "Mundo X con carriles: $sha"
