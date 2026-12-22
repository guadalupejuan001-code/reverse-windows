#!/bin/bash
# Linux x86_64. Compila en serie, sin alterar los repositorios de la entrega.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/reloj-flags"
cd "$here/../Prime"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
git archive f1678c1162bf47ab5fc47d2fe3c80173c1a4c71d | tar -xf - -C "$tmp"
mkdir -p "$tmp/deps/mundo-X"
git -C deps/mundo-X archive 6291c1261bdeaa0885f884a438572c84cc305edd | tar -xf - -C "$tmp/deps/mundo-X"
for dep in REVERSE-PC GPU-VIRTUAL Virtual-qSSD-;do ln -s "$PWD/deps/$dep" "$tmp/deps/$dep";done
source "$here/flags-original"
mkdir -p "$here/obj"
python3 -B scripts/prepare_quantum_ram_compat.py --mundo-x "$PWD/deps/mundo-X" --reverse-pc "$PWD/deps/REVERSE-PC" --output "$tmp/compat"
g++ -std=c++17 -O2 -pthread -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -frounding-math -ffp-contract=off -fvisibility=hidden -I"$tmp/compat" -Isrc -Ideps/REVERSE-PC/src -Ideps/mundo-X/native/include -Ideps/mundo-X/pc-android/native -c src/quantum_ram_authority.cpp -o "$here/obj/quantum.o"
for path in qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp deps/mundo-X/native/src/ether_transform.cpp deps/mundo-X/native/src/ether_neon.cpp;do
 g++ "${common[@]}" "${boot[@]}" -O2 -c "$path" -o "$here/obj/$(basename "$path" .cpp).o"
done
compile_probe() {
  g++ "${common[@]}" "${boot[@]}" "${clock_flags[@]}" -std=c++17 -DNDEBUG -O2 -Itests tests/linux_boot_probe.cpp "$here"/obj/*.o -lz -ldl -o "$here/$1"
}
(cd "$tmp" && compile_probe original)
source "$here/flags"
compile_probe cubo
