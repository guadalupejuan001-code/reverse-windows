#!/usr/bin/env bash
# Integrate the corrections into one prepared 132.15 tree: WORK [--pruebas]
# (WORK is the --destino of preparar.py).
# The engine fix becomes a commit of Mundo X, Prime pins it and takes the test
# fixes and a new version name, so the APK build keeps its clean-checkout and
# exact-pin rules. Fixed authorship and dates make both commits reproducible.
set -euo pipefail
work=$(realpath "$1")
here=$(cd "$(dirname "$0")" && pwd)
prime="$work/lab/Prime"
mx="$prime/deps/mundo-X"
export GIT_AUTHOR_NAME='Claude' GIT_AUTHOR_EMAIL='noreply@anthropic.com'
export GIT_COMMITTER_NAME='Claude' GIT_COMMITTER_EMAIL='noreply@anthropic.com'
export GIT_AUTHOR_DATE='2026-12-16T12:00:00Z' GIT_COMMITTER_DATE='2026-12-16T12:00:00Z'
commit() { git -C "$1" -c commit.gpgsign=false -c core.autocrlf=false commit -q -m "$2"; }

test -z "$(git -C "$mx" status --porcelain)"
test -z "$(git -C "$prime" status --porcelain)"
before=$(git -C "$mx" rev-parse HEAD)
git -C "$mx" apply "$here/motor.patch"
git -C "$mx" add -A
commit "$mx" 'RAM lane: XCHG between registers stays on the lane; only its memory form goes to the control bus'
after=$(git -C "$mx" rev-parse HEAD)

git -C "$prime" apply "$here/pruebas.patch"
python3 - "$prime" "$before" "$after" <<'PY'
import pathlib, sys
prime, before, after = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
lock = prime / 'config/dependencies.lock.json'
text = lock.read_text(encoding='utf-8')
assert text.count(before) == 1
lock.write_text(text.replace(before, after), encoding='utf-8')
manifest = prime / 'config/integration-manifest.json'
text = manifest.read_text(encoding='utf-8')
old, new = '1.0.0-132.15-laplace.carriles16.1', '1.0.0-132.15-laplace.carriles16.2'
assert text.count(old) == 1
manifest.write_text(text.replace(old, new), encoding='utf-8')
PY
git -C "$prime" add -A
commit "$prime" '132.15 carriles16.2: pin the RAM lane XCHG fix of Mundo X; C06 counter check and bus policy test follow the code'
python3 "$prime/scripts/verify_deps.py" > /dev/null
test -z "$(git -C "$prime" status --porcelain)"
echo "INTEGRADO prime=$(git -C "$prime" rev-parse HEAD) mundo_x=$after version=1.0.0-132.15-laplace.carriles16.2"

# --pruebas: a second pair of commits for the test jobs only. The APK is built
# from the tree above. These bring tests up to the engine (and one header
# include that only an x86 host needs), so the suite can compile and run them.
[ "${2:-}" = --pruebas ] || exit 0
git -C "$mx" apply "$here/pruebas-mundo-x.patch"
git -C "$mx" add -A
commit "$mx" 'Tests follow the engine: bus mutex type, #GP for absent MSRs, PC=01, version table size, director'
tests=$(git -C "$mx" rev-parse HEAD)
git -C "$prime" apply "$here/pruebas-prime.patch"
python3 - "$prime" "$after" "$tests" <<'PY'
import pathlib, sys
lock = pathlib.Path(sys.argv[1]) / 'config/dependencies.lock.json'
text = lock.read_text(encoding='utf-8')
assert text.count(sys.argv[2]) == 1
lock.write_text(text.replace(sys.argv[2], sys.argv[3]), encoding='utf-8')
PY
git -C "$prime" add -A
commit "$prime" 'Suite: pin the Mundo X test corrections; the snapshot test follows the JSON layout'
python3 "$prime/scripts/verify_deps.py" > /dev/null
test -z "$(git -C "$prime" status --porcelain)"
echo "INTEGRADO_PRUEBAS prime=$(git -C "$prime" rev-parse HEAD) mundo_x=$tests"
