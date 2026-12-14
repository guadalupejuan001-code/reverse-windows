#!/usr/bin/env bash
# RAM lanes (carriles) on top of a restored tree:
#   pc      Prime PC 10        (after etapa1/pc/restaurar.sh)
#   ubuntu  Terminal-X Ubuntu  (after etapa1/terminalx/ubuntu-real/restaurar.sh)
# Usage: aplicar.sh FOLDER_WITH_PATCHES [pc|ubuntu]
set -euo pipefail
c="$1"; variant="${2:-pc}"
case "$variant" in
  pc) base=bc5d6947a06242b57eadbcb14dd3db6dc79102ce; mundo=mundo-carriles.patch; prime=prime-carriles.patch ;;
  ubuntu) base=284711885d23123805b140b153c4508157db22c9; mundo=mundo-carriles-ubuntu.patch; prime=prime-carriles-ubuntu.patch ;;
  *) echo "variante desconocida: $variant" >&2; exit 2 ;;
esac
root="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
cd "$root"
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = "$base"
  git apply --index "$c/$mundo"
  export GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com
  export GIT_COMMITTER_NAME=Claude GIT_COMMITTER_EMAIL=noreply@anthropic.com
  GIT_AUTHOR_DATE=2026-12-13T12:00:00Z GIT_COMMITTER_DATE=2026-12-13T12:00:00Z \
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
git apply "$c/$prime"
git apply "$c/muestras.patch"
grep -q 'bool ram_lanes_ = true;' src/c06_motherboard.hpp
grep -q 'bus_batch_candidate' src/c06_motherboard.hpp
# The APK build requires a clean checkout at one commit.
git add -A
GIT_AUTHOR_NAME=Claude GIT_AUTHOR_EMAIL=noreply@anthropic.com GIT_COMMITTER_NAME=Claude \
GIT_COMMITTER_EMAIL=noreply@anthropic.com GIT_AUTHOR_DATE=2026-12-13T12:00:00Z GIT_COMMITTER_DATE=2026-12-13T12:00:00Z \
  git -c commit.gpgsign=false commit -qm "Carriles ($variant): RAM lanes always on"
test -z "$(git status --porcelain)"
echo "Carriles ($variant) siempre activos. Mundo X: $sha"
bash "$c/director/aplicar.sh" "$c/director" "$variant"
