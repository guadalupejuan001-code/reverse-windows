#!/usr/bin/env bash
# Production session shared by the Android JNI and the Windows ISO harness.
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w132j/aplicar-pc.sh" "$here/../w132j"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 8b52194079404ceca299811b380d94bf9cf09af9
test "$(git -C deps/mundo-X rev-parse HEAD)" = 08fbbdedf7727606925b32f66524db8d32dd6b20
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T15:13:00-0500 GIT_COMMITTER_DATE=2026-12-15T15:13:00-0500
(
 cd deps/mundo-X
 git update-index --refresh
 git apply --index "$here/cpu.patch"
 git -c commit.gpgsign=false commit -qm "Laplace: keep lookup metadata together and exactly match short blocks"
)
git update-index --refresh
python3 - "$(git -C deps/mundo-X rev-parse HEAD)" <<'PY'
import sys
from pathlib import Path
for path,old,new in [
 ('dependencies.lock.json','08fbbdedf7727606925b32f66524db8d32dd6b20',sys.argv[1]),
 ('integration-manifest.json','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.10','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.11')]:
 p=Path('config')/path
 assert p.read_text().count(old)==1
 p.write_text(p.read_text().replace(old,new))
PY
git add config/dependencies.lock.json config/integration-manifest.json
git -c commit.gpgsign=false commit -qm "Prime: connect the compact guarded lookup to candidate 132.11"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_11 prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
