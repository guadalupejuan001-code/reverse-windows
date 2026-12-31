#!/usr/bin/env bash
# franky sobre Q3 + Salto 1.0 (Windows Reverse 132.15, rama laplace/q3-salto-1):
#   Q3 + Salto tal cual (preparar.py restaura sus cinco repositorios con sus commits exactos) →
#   q3-mundox.patch (Éter de Reverse D Linux: desplazamientos tras otro productor y de 16 bits, IMUL/MUL,
#   ADC/SBB, MOVZX desde AH-BH, XOR/OR/AND a RAM; bucles reales del arranque en la prueba fija) →
#   q3-prime.patch (Terminal-X/Reverse Linux, Laplace fases 1 a 3, la máquina con Bluetooth y la ISO
#   elegida, franky: la IA encima y la máquina debajo, los 16 procesadores en sus carriles con Laplace).
set -euo pipefail
r="$GITHUB_WORKSPACE/etapa1/terminalx/reverse-linux"
base="$RUNNER_TEMP/q3"
rm -rf "$base" && mkdir -p "$base"
git -C "$GITHUB_WORKSPACE" fetch --no-tags --depth=1 origin laplace/q3-salto-1
git -C "$GITHUB_WORKSPACE" archive FETCH_HEAD laplace/salto-1/Q3-Salto-1 | tar -x -C "$base"
q3="$base/laplace/salto-1/Q3-Salto-1"
python3 "$q3/preparar.py"
prime="$q3/Prime"
export GIT_AUTHOR_NAME="Reverse Linux" GIT_AUTHOR_EMAIL="reverse-linux@example.invalid"
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
export GIT_AUTHOR_DATE=2026-12-18T12:00:00Z GIT_COMMITTER_DATE=2026-12-18T12:00:00Z
git -C "$prime/deps/mundo-X" apply --index --binary "$r/q3-mundox.patch"
git -C "$prime/deps/mundo-X" -c commit.gpgsign=false commit -qm "Mundo X: Éter de Reverse D Linux e intérprete Mundo X sobre Q3 + Salto"
test "$(git -C "$prime/deps/mundo-X" rev-parse HEAD)" = 7194ea62124db440c80e28f504224a3afda3bb77
git -C "$prime" apply --index --binary "$r/q3-prime.patch"
git -C "$prime" -c commit.gpgsign=false commit -qm "franky sobre Q3 + Salto: Reverse D Linux, Laplace completo, IA encima y máquina debajo"
# bits32.patch: los programas de 32 bits también van por el traductor. Cada instrucción se lee como su gemela de 64 bits y usa sus piezas ARM.
# Trae además dos arreglos que valen también en 64 bits: el segundo guardado sobre código propio en un mismo tramo, y el carril que
# volvía a una página cambiada y entraba al código traducido de la página anterior (PRUEBA_COLA).
# Y un tercero: si una suma de varias celdas falla (#XM) a medias, las marcas de MXCSR de las celdas anteriores no se quedan (PRUEBA_ESTADO).
antes="$(git -C "$prime/deps/mundo-X" rev-parse HEAD)"
git -C "$prime/deps/mundo-X" apply --index --binary "$r/bits32.patch"
git -C "$prime/deps/mundo-X" -c commit.gpgsign=false commit -qm "Mundo X: programas de 32 bits por el traductor"
sed -i "s/$antes/$(git -C "$prime/deps/mundo-X" rev-parse HEAD)/" "$prime/config/dependencies.lock.json"
git -C "$prime" add config/dependencies.lock.json
# salida.patch: la gráfica entrega la pantalla y el puntero directo al teléfono (la imagen no pasa por la CPU).
git -C "$prime" apply --index --binary "$r/salida.patch"
# sombreadores.patch: el motor OpenGL entiende a los programas GTK4 (sombreadores largos, recorte 0..1, puntos contados desde abajo).
git -C "$prime" apply --index --binary "$r/sombreadores.patch"
# giro.patch: la CPU prepara mientras la gráfica pinta (sin esperar tras cada entrega; memoria de trabajo circular).
git -C "$prime" apply --index --binary "$r/giro.patch"
# lista.patch: Linux anota el pedido y sigue; el motor OpenGL lo hace en su propio hilo, fuera del bus de la máquina.
git -C "$prime" apply --index --binary "$r/lista.patch"
# lienzos.patch: varios lienzos abiertos a la vez; volver a uno ya no lo cierra y lo abre otra vez.
git -C "$prime" apply --index --binary "$r/lienzos.patch"
# recetas.patch: lo que la gráfica prepara para cada pareja de sombreadores se guarda y sirve en el próximo arranque.
git -C "$prime" apply --index --binary "$r/recetas.patch"
# grupo.patch: el motor reúne completo lo que va a un lienzo antes de escribirlo; el paso transforma (grupo.hpp) lo recibe entero.
git -C "$prime" apply --index --binary "$r/grupo.patch"
# directx.patch: la tarjeta DirectX pone su salida (en la app nadie la ponía y ningún motor arrancaba) y un motor que no puede no tumba la máquina.
git -C "$prime" apply --index --binary "$r/directx.patch"
# tarjeta.patch: GPU Mundo X. Una sola puerta de Vulkan para OpenGL, Vulkan y DirectX; detrás, el controlador propio (Turnip reconstruido:
# memoria de 8 bits, estado mínimo compacto) y, si no puede, el del teléfono.
git -C "$prime" apply --index --binary "$r/tarjeta.patch"
# sonido.patch: la tarjeta de sonido avanza a tiempo real (antes devolvía todo de golpe, Linux la daba por parada y salía silencio).
git -C "$prime" apply --index --binary "$r/sonido.patch"
# directx32.patch: DirectX 9, 10 y 11 en 32 bits y DirectX 10 en 64, por la misma GPU Mundo X; un rechazo de la tarjeta llega al juego como error.
git -C "$prime" apply --index --binary "$r/directx32.patch"
git -C "$prime" -c commit.gpgsign=false commit -qm "Salida directa: Adreno a pantalla, puntero en la gráfica y orden en la corriente del motor"
test -z "$(git -C "$prime" status --porcelain)"
(cd "$prime" && python3 scripts/verify_deps.py)
echo "PRIME=$prime" >> "${GITHUB_ENV:-/dev/null}"
