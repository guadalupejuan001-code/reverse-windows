#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
iso=${1:?ruta a la ISO}
target=${2:-FIJO}
cpu=${CPU_FIJA:-8}
test "$(stat -c %s "$iso")" = 5827438592
echo "bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492  $iso" | sha256sum -c -
mkdir -p corridas builds
dest=corridas/"$target"
mkdir "$dest"
sed -e 's/bool coordinator() const {return .*;}/bool coordinator() const {return true;}/' \
    -e 's/if (!delta || !steps) return;/return;/' bench/arranque.cpp > "$dest/fijo.cpp"
grep -Fq 'bool coordinator() const {return true;}' "$dest/fijo.cpp"
export RUNNER="$root/$dest/fijo.cpp"
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 OMP_THREAD_LIMIT=1 LP_NUM_THREADS=1
for k in A B;do
  src=base
  if [ "$k" = B ]; then src=lab/Prime; fi
  exe=builds/fijo$k
  date -u
  taskset -c "$cpu" bash bench/compilar.sh "$src" "$exe" > "$dest/$k-build.log" 2>&1
  sha256sum "$exe/run" >> "$dest/ejecutables.sha256"
  date -u
  taskset -c "$cpu" "$exe/run" "$iso" "$dest/disco$k" "$dest/$k" 1800 3600000000 > "$dest/$k.log" 2>&1
  tail -n 2 "$dest/$k.log"
done
date -u
