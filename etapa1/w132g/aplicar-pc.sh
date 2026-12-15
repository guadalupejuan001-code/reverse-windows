#!/usr/bin/env bash
# Production session shared by the Android JNI and the Windows ISO harness.
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w132/aplicar-pc.sh" "$here/../w132"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 083c6794274f519e1a3db3bea265892294fde22a
test "$(git -C deps/mundo-X rev-parse HEAD)" = 3b18629125dc58473708abc081f7450ba85947e0
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T02:45:00-0500 GIT_COMMITTER_DATE=2026-12-15T02:45:00-0500
(
 cd deps/mundo-X
 git update-index --refresh
 git apply --index "$here/cpu.patch"
 git -c commit.gpgsign=false commit -qm "Laplace: use shift stopping times and guarded laws on native chains"
)
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - "$(git -C deps/mundo-X rev-parse HEAD)" <<'PY'
import sys
from pathlib import Path
for path,old,new in [
 ('dependencies.lock.json','3b18629125dc58473708abc081f7450ba85947e0',sys.argv[1]),
 ('integration-manifest.json','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.6','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.7')]:
 p=Path('config')/path
 assert p.read_text().count(old)==1
 p.write_text(p.read_text().replace(old,new))
PY
git add config/dependencies.lock.json config/integration-manifest.json
git -c commit.gpgsign=false commit -qm "Prime: connect Laplace to the complete UEFI session and account for each processor"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_7 prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
