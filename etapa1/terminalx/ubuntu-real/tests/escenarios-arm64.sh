#!/usr/bin/env bash
# La verificación de Mundo X exige el árbol original, también para los tests.
# Compilar estos dos escenarios de integración en el directorio de pruebas de Prime.
set -euo pipefail
prime=$(realpath -e "${1:?ruta a Prime}")
here=$(cd "$(dirname "$0")" && pwd)
mx="$prime/deps/mundo-X"
out="$prime/tests/terminalx"
mkdir -p "$out"
cp "$mx"/pc-android/native/tests/x86_{evolution_law,law_composer}_test.cpp "$out/"
patch -s -p4 -d "$out" < "$here/fin-de-bucle.diff"
python3 - "$prime" <<'PY'
from pathlib import Path
import sys
prime = Path(sys.argv[1])
cmake = prime/'CMakeLists.txt'
s = cmake.read_text()
for name in ('x86_evolution_law_test.cpp', 'x86_law_composer_test.cpp'):
    p = prime/'tests'/'terminalx'/name
    code = p.read_text()
    assert code.count('#include "../pc_machine.hpp"') == 1
    p.write_text(code.replace('#include "../pc_machine.hpp"', '#include "pc_machine.hpp"'))
    needle = '"${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/' + name + '"'
    destination = 'tests/terminalx/' + name
    if s.count(needle) + s.count(destination) != 1:
        raise RuntimeError('Revisar la fuente del ensayo ' + name)
    s = s.replace(needle, destination)
cmake.write_text(s)
PY
git -C "$mx" diff --exit-code HEAD -- pc-android/native native
# Separar las operaciones que puede resolver el director de las que el
# planificador con el bus compartido tiene que devolver al intérprete.
patch -s -o "$out/laplace_family_diagnostic_test.cpp" "$prime/tests/laplace_family_diagnostic_test.cpp" < "$here/familias-arm64.diff"
if ! grep -q 'tests/terminalx/laplace_family_diagnostic_test.cpp' "$prime/CMakeLists.txt"; then
    cat >> "$prime/CMakeLists.txt" <<'CMAKE'

if(BUILD_TESTING)
  set_property(TARGET reverse_windows_laplace_family_diagnostic_test PROPERTY SOURCES
               tests/terminalx/laplace_family_diagnostic_test.cpp)
endif()
CMAKE
fi
