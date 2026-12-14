#!/usr/bin/env bash
# Apply after the original lanes commit in both restored Prime trees.
set -euo pipefail
dir="$1"
variant="$2"
export GIT_AUTHOR_NAME=Codex GIT_AUTHOR_EMAIL=codex@users.noreply.github.com
export GIT_COMMITTER_NAME=Codex GIT_COMMITTER_EMAIL=codex@users.noreply.github.com
export GIT_AUTHOR_DATE=2026-12-14T12:15:00Z GIT_COMMITTER_DATE=2026-12-14T12:15:00Z
adapt() {
  # Terminal-X predates the private ordered-law bus parameter.
  if [[ "$variant" == ubuntu ]]; then
    sed -e '/try_memory_law_batch(/s/, *bus)/)/g' -e '/try_memory_law_batch(/s/, *\&held)/)/g' "$1"
  else
    cat "$1"
  fi
}
(
  cd deps/mundo-X
  adapt "$dir/mundo.patch" | git apply --index -
  for file in x86_laplace_dispatch.hpp x86_laplace_dispatch.inc; do
    test ! -e "pc-android/native/$file"
    adapt "$dir/$file" > "pc-android/native/$file"
    git add "pc-android/native/$file"
  done
  git apply --index "$dir/limites.patch" "$dir/memoria-$variant.patch"
  git apply --index "$dir/rep-qram.patch"
  git apply --index "$dir/control.patch"
  git -c commit.gpgsign=false commit -qm 'Laplace: supervise operators, rank decoder probes and extend packed runs'
  test -z "$(git status --porcelain)"
)
sha=$(git -C deps/mundo-X rev-parse HEAD)
adapt "$dir/prime.patch" | git apply -
git apply "$dir/metricas-$variant.patch"
git apply "$dir/rep-metricas.patch"
git apply "$dir/turnos-$variant.patch"
python3 - "$sha" <<'PY'
import json,sys
from pathlib import Path
p = Path('config/dependencies.lock.json')
d = json.loads(p.read_text())
mx, = (c for c in d['components'] if c['key'] == 'mundo_x')
mx['commit'] = sys.argv[1]
p.write_text(json.dumps(d, indent=2) + '\n')
PY
git add src/c06_motherboard.hpp src/android_boot_session.hpp config/dependencies.lock.json
git -c commit.gpgsign=false commit -qm "Prime ($variant): feed bus pressure and NVMe demand back to Laplace"
test -z "$(git status --porcelain)"
echo "Laplace ($variant) Mundo X $sha"
