#!/usr/bin/env bash
# Apply to a separate clean reconstruction of 132.6, never to the 132.6 control.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
cd "$1"
test "$(git rev-parse 'HEAD^{tree}')" = 083c6794274f519e1a3db3bea265892294fde22a
test "$(git -C deps/mundo-X rev-parse HEAD)" = 3b18629125dc58473708abc081f7450ba85947e0
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T02:27:00-0500 GIT_COMMITTER_DATE=2026-12-15T02:27:00-0500
sha256sum -c "$here/../../fuentes.sha256"
(
 cd deps/mundo-X
 git update-index --refresh
 git apply --index "$here/cpu.patch"
 git -c commit.gpgsign=false commit -qm "Laplace: infer a stopping time for a variable shift"
)
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - "$(git -C deps/mundo-X rev-parse HEAD)" <<'PY'
import sys
from pathlib import Path
p=Path('config/dependencies.lock.json')
old='3b18629125dc58473708abc081f7450ba85947e0'
assert p.read_text().count(old)==1
p.write_text(p.read_text().replace(old,sys.argv[1]))
PY
git add config/dependencies.lock.json
git -c commit.gpgsign=false commit -qm "Prime: record variable shift steps as a subset of register laws"
sha256sum -c "$here/fuentes.sha256"
echo "SHIFT_APPLY prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
