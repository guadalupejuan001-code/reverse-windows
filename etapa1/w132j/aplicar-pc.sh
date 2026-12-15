#!/usr/bin/env bash
# Production session shared by the Android JNI and the Windows ISO harness.
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w132i/aplicar-pc.sh" "$here/../w132i"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 9741b874c9e04d89c95b0462295f93c66dd419f3
test "$(git -C deps/mundo-X rev-parse HEAD)" = c9d6669fe5dc9e3616902599d0a12a4d61f818a3
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T13:30:00-0500 GIT_COMMITTER_DATE=2026-12-15T13:30:00-0500
(
 cd deps/mundo-X
 git update-index --refresh
 git apply --index "$here/cpu.patch"
 git -c commit.gpgsign=false commit -qm "Laplace: retain proven branch outcomes and keep deferred sites on the native chain"
)
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - "$(git -C deps/mundo-X rev-parse HEAD)" <<'PY'
import sys
from pathlib import Path
for path,old,new in [
 ('dependencies.lock.json','c9d6669fe5dc9e3616902599d0a12a4d61f818a3',sys.argv[1]),
 ('integration-manifest.json','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.9','1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.10')]:
 p=Path('config')/path
 assert p.read_text().count(old)==1
 p.write_text(p.read_text().replace(old,new))
PY
git add config/dependencies.lock.json config/integration-manifest.json
git -c commit.gpgsign=false commit -qm "Prime: shorten balanced bus trials and record guarded branch reuse"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_10 prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
