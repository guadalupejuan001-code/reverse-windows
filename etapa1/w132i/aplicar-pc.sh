#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w132h/aplicar-pc.sh" "$here/../w132h"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = a549993a323ef08ca1cccfb344f1418129165507
test "$(git -C deps/mundo-X rev-parse HEAD)" = c9d6669fe5dc9e3616902599d0a12a4d61f818a3
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T04:33:00-0500 GIT_COMMITTER_DATE=2026-12-15T04:33:00-0500
git update-index --refresh
git apply --index "$here/prime.patch"
git -c commit.gpgsign=false commit -qm "Prime: share one bounded zero-fill credit across all SMP jobs"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_9 prime=$(git rev-parse HEAD) mundo=$(git -C deps/mundo-X rev-parse HEAD)"
