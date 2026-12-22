#!/bin/bash
# Linux x86_64. Compila en serie, sin alterar los repositorios de la entrega.
set -euo pipefail
here="$PWD/prueba"
source "$here/../cubo/banco/reloj-flags"
cd cubo/Prime
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
source "$here/../cubo/banco/flags-original"
mkdir -p "$here/obj"
python3 -B scripts/prepare_quantum_ram_compat.py --mundo-x "$PWD/deps/mundo-X" --reverse-pc "$PWD/deps/REVERSE-PC" --output "$tmp/compat"
g++ -std=c++17 -O2 -pthread -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=512 -frounding-math -ffp-contract=off -fvisibility=hidden -I"$tmp/compat" -Isrc -Ideps/REVERSE-PC/src -Ideps/mundo-X/native/include -Ideps/mundo-X/pc-android/native -c src/quantum_ram_authority.cpp -o "$here/obj/quantum.o"
for path in qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp deps/mundo-X/native/src/ether_transform.cpp deps/mundo-X/native/src/ether_neon.cpp;do
 g++ "${common[@]}" "${boot[@]}" -O2 -c "$path" -o "$here/obj/$(basename "$path" .cpp).o"
done
