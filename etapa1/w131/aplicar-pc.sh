#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$1" && pwd)"
bash "$here/../w130/aplicar-pc.sh" "$here/../w130"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
test "$(git rev-parse 'HEAD^{tree}')" = 1ef2b3c9dd06cb30773e214ad806e27e2fd0a835
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-14T23:40:00-0500 GIT_COMMITTER_DATE=2026-12-14T23:40:00-0500
(
  cd deps/mundo-X
  test "$(git rev-parse HEAD)" = 3367a697c6004f575792aacc51282b30b1966b79
  git update-index --refresh
  git apply --index "$here/cpu.patch"
  cp "$here/series_advisor.hpp" pc-android/native/
  git add pc-android/native/series_advisor.hpp
  git -c commit.gpgsign=false commit -qm "Laplace: supervise new SIMD probes and compose exact register effects"
  test -z "$(git status --porcelain)"
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
git update-index --refresh
git apply --index "$here/prime.patch"
python3 - "$sha" <<'PY'
import json,sys
from pathlib import Path
lock=Path('config/dependencies.lock.json')
old='3367a697c6004f575792aacc51282b30b1966b79'
assert lock.read_text().count(old)==1
lock.write_text(lock.read_text().replace(old,sys.argv[1]))
p=Path('config/integration-manifest.json')
d=json.loads(p.read_text())
assert d['qram_release']['version_code']==130
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.21-candidate',
    version_code=131,package_suffix='.alpha1.laplace.prueba12.etapa1.m131',label='Windows Reverse 131 Laplace')
p.write_text(json.dumps(d,indent=2,ensure_ascii=False)+'\n')
PY
git add config/{dependencies.lock,integration-manifest}.json
git -c commit.gpgsign=false commit -qm "Prime: expose Laplace probe, composition and fallback counters"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
sha256sum -c "$here/fuentes.sha256"
echo "PRIME_131_PASS prime=$(git rev-parse HEAD) mundo=$sha"
