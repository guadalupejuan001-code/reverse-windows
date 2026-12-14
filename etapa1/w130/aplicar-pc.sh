#!/usr/bin/env bash
set -euo pipefail
c="$1"
bash "$c/../w129/aplicar-pc.sh" "$c/../w129"
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com GIT_COMMITTER_NAME=Codex
export GIT_COMMITTER_EMAIL=codex@users.noreply.github.com GIT_AUTHOR_DATE=2026-12-14T22:47:00Z GIT_COMMITTER_DATE=2026-12-14T22:47:00Z
test "$(git rev-parse 'HEAD^{tree}')" = 46eddb93cea036c954841a98bf782dd15b4fe821
(
 cd deps/mundo-X
 test "$(git rev-parse HEAD)" = d16be47d49162bdb553ec3dca5787e28137716c8
 git update-index --refresh
 git apply --index "$c/cpu.patch"
 cp "$c"/x86_laplace_series.{inc,hpp} pc-android/native/
 git add pc-android/native/x86_laplace_series.{inc,hpp}
 git -c commit.gpgsign=false commit -qm "Laplace learns bounded x64 sequences at the scalar boundary"
 test -z "$(git status --porcelain)"
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
git update-index --refresh
git apply --index "$c/placa.patch"
sed -i "s/d16be47d49162bdb553ec3dca5787e28137716c8/$sha/" config/dependencies.lock.json
git add config/dependencies.lock.json
git -c commit.gpgsign=false commit -qm "Prime routes residual work through Laplace on main CPU, peers and RAM lanes"
python3 - <<'PY'
import json
from pathlib import Path
p=Path('config/integration-manifest.json')
d=json.loads(p.read_text())
d['qram_release'].update(version_name='1.0.0-alpha.1-laplace.12-etapa.1.20-series',version_code=130,
  package_suffix='.alpha1.laplace.prueba12.etapa1.m130',label='Windows Reverse 130 Laplace')
p.write_text(json.dumps(d,indent=2,ensure_ascii=False)+'\n')
PY
git add config/integration-manifest.json
git -c commit.gpgsign=false commit -qm "Windows Reverse 130 Laplace"
test -z "$(git status --porcelain)"
python3 scripts/verify_deps.py
test "$sha" = 3367a697c6004f575792aacc51282b30b1966b79
test "$(git rev-parse 'HEAD^{tree}')" = 1ef2b3c9dd06cb30773e214ad806e27e2fd0a835
sha256sum -c "$c/fuentes-iso.sha256"
echo "130 lista. Prime $(git rev-parse HEAD) Mundo X $sha"
