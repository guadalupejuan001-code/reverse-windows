#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w131/aplicar-pc.sh" "$here/../w131"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 09618231e5c8df640c2867f9b7e7c46ccdd97362
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-15T01:08:00-0500 GIT_COMMITTER_DATE=2026-12-15T01:08:00-0500
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = c46e9ea2f8b36b0210e58862353d42faf1da2aed
  git update-index --refresh
  git apply --index "$here/cpu.patch"
  git -c commit.gpgsign=false commit -qm "Laplace: prove polynomial recurrences and compose guarded integer and memory laws with guarded terminal reuse and precomputed dispatch"
  test -z "$(git status --porcelain)"
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - "$sha" <<'PY'
import json,sys
from pathlib import Path
lock=Path('config/dependencies.lock.json')
old='c46e9ea2f8b36b0210e58862353d42faf1da2aed'
assert lock.read_text().count(old)==1
lock.write_text(lock.read_text().replace(old,sys.argv[1]))
p=Path('config/integration-manifest.json')
d=json.loads(p.read_text())
assert d['qram_release']['version_code']==131
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.22-candidate.5',
    version_code=132,package_suffix='.alpha1.laplace.prueba12.etapa1.m132',label='Windows Reverse 132 Laplace')
p.write_text(json.dumps(d,indent=2,ensure_ascii=False)+'\n')
PY
git add config/{dependencies.lock,integration-manifest}.json
git -c commit.gpgsign=false commit -qm "Prime: measure induced, replayed and substituted instructions and report exact reuse of memory and register results"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_132_PASS prime=$(git rev-parse HEAD) mundo=$sha"
