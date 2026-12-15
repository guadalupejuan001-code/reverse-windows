#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w132g/aplicar-pc.sh" "$here/../w132g"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 17ed66f16fb38d9768f168c1b68f5629ede30714
test "$(git -C deps/mundo-X rev-parse HEAD)" = c9d6669fe5dc9e3616902599d0a12a4d61f818a3
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T03:12:00-0500 GIT_COMMITTER_DATE=2026-12-15T03:12:00-0500
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - <<'PY'
from pathlib import Path
p=Path('config/integration-manifest.json')
old='1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.7'
assert p.read_text().count(old)==1
p.write_text(p.read_text().replace(old,old[:-1]+'8'))
PY
git add config/integration-manifest.json
git -c commit.gpgsign=false commit -qm "Prime: preserve page regions under serial bus grants with bounded accounting"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_8 prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
