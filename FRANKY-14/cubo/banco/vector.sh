#!/bin/bash
# El test legado exige que se use el intérprete vectorial. La ejecución
# ordinaria puede tomar Mundo X antes. Ensaya las dos rutas sin cambiar el motor.
set -eu
B=$(cd "$(dirname "$0")" && pwd)
cd "$B/../Prime"
source "$B/flags"
source "$B/reloj-flags"
sed '/^int main(int argc, char\*\* argv) {/a\    if (std::getenv("SOLO_VECTOR")) cosmic_pc::Cpu::set_mundo_x_everywhere(false);' tests/portable_interpreter_block_test.cpp > "$B/vector.cpp"
g++ --param ggc-min-expand=15 --param ggc-min-heapsize=32768 "${common[@]}" "${boot[@]}" "${clock_flags[@]}" -O0 -g0 -Itests "$B/vector.cpp" "$B"/obj/*.o -lz -ldl -o "$B/vector"
"$B/vector" || echo 'El despacho ordinario no llegó al intérprete vectorial.'
SOLO_VECTOR=1 "$B/vector"
