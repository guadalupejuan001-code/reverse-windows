# Laplace 7: el bus de 512 bits encendido y medido

Laplace 6 más una sola cosa: el bus de RAM pasa de 256 a 512 bits, con su
transporte masivo y el de VRAM encendidos, y la máquina mide en el propio
dispositivo cuánto lleva cada transporte y lo escribe en el diagnóstico.

Esta revisión cambia una regla de la base v82 («conservar bus 256 bits») por
orden de X. Laplace 6 queda como la referencia de 256 bits.

## Qué había y qué estaba apagado

El bus de 512 bits ya venía en la base (revisión de buses v88), como opción de
compilación, con dos piezas apagadas:

- **RAM 512 masivo** (`REVERSE_WINDOWS_RAM_BUS512_BULK`). Con el bus de 512,
  una transferencia de hasta 128 bytes va en operandos de 64 bytes; una más
  larga se dejaba a la copia del anfitrión (`memmove`). El masivo las mueve
  también en operandos de 64 bytes.
- **VRAM 512** (`REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512`), que además
  necesitaba que alguien lo activara al arrancar; nadie lo hacía.

Quien los dejó apagados anotó el motivo: quedan opcionales hasta que superen a
la copia del anfitrión en el dispositivo de destino.

## Qué se midió antes de encender

Banco `reverse_windows_bus_caudal_bench` en ARM64 real (runner de CI,
Neoverse-V3, clang 18.1.3, corrida 48290482525), MiB por segundo, mediana de
tres rondas. `512` es todo el recorrido en operandos de 64 bytes.

| Bytes por transferencia | Copia del anfitrión | Bus 256 | 512 |
|---:|---:|---:|---:|
| 4 | 1 223 | 1 210 | 1 218 |
| 32 | 10 718 | 10 691 | 10 936 |
| 64 | 21 494 | 21 959 | 21 945 |
| 128 | 34 104 | 35 821 | 39 848 |
| 145 | 30 661 | 30 543 | 38 842 |
| 256 | 42 638 | 42 601 | 42 325 |
| 1 024 | 73 288 | 73 312 | 66 904 |
| 4 096 | 87 723 | 87 731 | 78 492 |
| 65 536 | 88 702 | 88 741 | 80 036 |
| 1 048 576 | 73 981 | 75 070 | 63 945 |
| 16 777 216 | 31 323 | 31 269 | 30 297 |

Con varios carriles copiando a la vez (16 MiB cada uno): un carril, 31 167
contra 31 352; dos, 36 214 contra 26 225; cuatro, 81 379 contra 43 601.

La ruta con base XOR de la QRAM por semilla (la que usa el teléfono): a
4 bytes, 1 013 con 256 y 1 202 con 512; a 4 096 bytes, 42 239 y 43 113.

Lectura:

1. Hasta 64 bytes da igual el ancho: manda el costo de la llamada.
2. Entre 65 y 255 bytes el bus de 512 lleva más: +11 % a 128 bytes y entre
   +10 % y +27 % a 145 bytes.
3. De 1 KiB en adelante el masivo de 512 lleva **menos** que la copia del
   anfitrión en esta máquina: −9 % a −15 %, y −46 % con cuatro carriles. La
   copia del anfitrión ya mueve la memoria en bloques de 64 bytes o más, con
   instrucciones que este procesador tiene para eso.
4. En la ruta XOR, 512 gana en los accesos de menos de 8 bytes y empata en el
   resto.

Encender el masivo para todos los tamaños habría bajado el caudal de las
transferencias grandes en esa máquina. El teléfono tiene otro procesador y
otra biblioteca; ahí no está medido.

## Qué hace Laplace 7

- **Bus de RAM de 512 bits** en toda la máquina (`ram_bus_width_bits` 512,
  64 bytes por transferencia).
- **Masivo de 512 con límite medido.** Mundo X gana `ram_bus::bulk512_limit`:
  el tamaño más largo que lleva el masivo; lo más largo va a la copia del
  anfitrión. Al arrancar una sesión, `bus_caudal::once()` mide en ese
  dispositivo la copia del anfitrión contra el transporte de 512 en ocho
  tamaños (8 bytes a 1 MiB) y con uno y cuatro carriles, y pone el límite donde
  el de 512 deja de ganar por al menos un 3 %. Entre dos tamaños medidos se
  queda a la mitad. El último tamaño además tiene que ganar con los cuatro
  carriles ocupados. Si el de 512 no gana ni en el primer tamaño, el masivo no
  se usa.
- **VRAM 512 encendido** en la sesión de la app, con el mismo límite.
- **El diagnóstico lo cuenta.** `ram_profile.ram_bus_caudal` trae, en MiB/s,
  lo que llevó cada transporte en ese dispositivo por tamaño
  (`caudal_transfers`), con varios carriles (`caudal_parallel`) y el límite
  elegido (`caudal_bulk512_limit_bytes`). La pantalla de RAM lo resume en la
  fila «Caudal medido del bus».

El límite elige entre dos transportes que mueven exactamente los mismos bytes.
No cambia qué se mueve, ni instrucciones, ni banderas, ni el contador de
instrucciones retiradas.

## Pruebas

- `reverse_windows_transport512_boundary`: todas las copias, solapes y páginas
  de guarda, ahora con seis posiciones del límite y con la ruta de 512 probada
  también en la compilación de 256.
- `reverse_windows_bus_caudal_limit`: la regla del límite sobre mediciones
  escritas a mano (gana una ventana, gana todo, pierde con los carriles
  ocupados, sin medir).
- `reverse_windows_bus_caudal`: el plan corto del dispositivo; cada transporte
  comprobado byte a byte.
- `reverse_windows_diagnostic_session_snapshot`: la sesión mide una vez, lo
  reporta, y el límite en vigor para RAM y VRAM es el medido.

## Los tres buses en una misma máquina (después de compilar la APK)

Corrida 48293719239, trabajo «Bus 256 vs 512 on one ARM64 host»: el bus de
256, el de 512 y el de 512 con masivo sin límite, siete rondas alternadas.

- **QRAM por semilla a través de la memoria real:** con 512, las lecturas de
  1 KiB bajan de 94,4 a 88,1 ns (−6,7 %) y las de 4 KiB de 341,1 a 320,0 ns
  (−6,2 %). Por debajo de 256 bytes no cambia.
- **Páginas densas:** igual con 512; con el masivo sin límite, +10,2 % a
  1 KiB y +13,8 % a 4 KiB. Es lo que el límite medido evita: esa máquina lo
  deja en 208 bytes.
- **DMA de NVMe:** sin cambio (+0,3 % a +1,0 %).
- **VRAM 512: más lento en todos los tamaños medidos.** Lecturas residentes
  de 64 bytes, de 4,6 a 5,8 ns (+27,6 %); de 256 bytes, de 5,8 a 8,6 ns
  (+48,7 %); de 4 KiB, de 43,9 a 47,2 ns (+7,6 %). El transporte suelto no es
  más lento a esos tamaños; lo que cuesta es su contabilidad en cada copia.
  La APK lo lleva encendido porque X lo pidió y porque así el diagnóstico
  cuenta por primera vez cuántos bytes pasan por VRAM en el teléfono
  (`guest_gpu.vram_payload_transport`). Con esta medición, lo indicado es
  volver a apagarlo en la siguiente revisión salvo que el teléfono diga otra
  cosa.

## Qué no se sabe

- **El efecto en el teléfono.** En la corrida de 3 h 41 min de Laplace 3 las
  transferencias largas por el bus sumaron unos 311 MB, el disco movió 17 KB y
  la GPU C08 no movió nada (Setup dibuja por VBE). Con ese tráfico el ancho no
  se nota. Donde puede notarse es en «Copiando archivos», que todavía no se
  alcanza.
- **Qué transporte gana en el Snapdragon.** Lo dirá `ram_bus_caudal` en el
  primer diagnóstico de Laplace 7.
- La medición dura unas decenas de milisegundos al crear la sesión, con el
  procesador recién despertado: sirve para comparar transportes entre sí, no
  como cifra absoluta del teléfono.
