# Windows Reverse alpha v1 Laplace

Alpha v1 con Laplace conectado en cada vCPU. Paquete
`com.reversewindows.android.eter.alpha1.laplace`, versión `1.0.0-alpha.1-laplace.2`
(código 91). Se instala junto a alpha v1 y empieza con su propio disco.

## Base

Laplace va encima de los cambios de rendimiento de ChatGPT/Codex, reproducidos
byte a byte desde sus parches (los cuatro commits tienen el mismo hash que su
manifiesto y que su CI 48156389781, 165/165 en ARM64 con 256 y con 512):

| Repo | Alpha v1 | Lecturas y 512 | Rendimiento | Laplace |
|---|---|---|---|---|
| Mundo X | `9d0d0a8` | `76d648e` | `f1afea6` | dos commits encima |
| Prime | `b21386d` | `a8ba703` | `186bdb5` | un commit encima |

Perfil de compilación, el que eligieron con su medición: RAM de 256 bits, spans
apagado, QRAM por bloques, reutilización densa, extensiones QSSD, scratch PRP
adaptativo y presentación residente encendidos; hash repetido y copia contigua
de VRAM apagados. 512 queda como alternativa (`-PramBusBits=512`).

La primera versión de Laplace (código 90) partía directamente de alpha v1
(Prime `b21386d`, Mundo X `9d0d0a8`).

## Qué decide Laplace en cada turno

En cada turno de cada vCPU el futuro sale de uno de cinco lugares:

1. **Conoce la ley y la aplica.** Los operadores exactos que ya existían: `rep`,
   suma PE, MULX/ADX, filas MulSub32 de CI, búsquedas, desplazamientos, ceros,
   contadores, rotación afín de RAM, MOVNTDQ, multiplicaciones, vector de estado.
2. **El mundo se repite: no lo recalcula.** Lo nuevo de esta versión (abajo).
3. **Ya lo vio antes: reutiliza el resultado.** Sin conectar todavía. Primero hay
   que saber qué se repite durante Setup.
4. **Es nuevo: lo calcula.** JIT ARM64 o intérprete.
5. **Depende de fuera: espera.** HLT, PAUSE, procesadores aparcados.

## El ciclo probado

Un tramo de bloques traducidos que vuelve al mismo RIP con los mismos registros
generales y las mismas banderas aritméticas, sin haber escrito memoria, está en
un ciclo cerrado. Los bloques traducidos solo leen RAM y solo cambian registros
generales, banderas aritméticas, RIP y memoria. Desde ese estado el procesador
repite el mismo ciclo, con los mismos pasos, mientras la RAM que lee no cambie.
Solo otro procesador, un dispositivo o una interrupción lo terminan.

La prueba se rompe con cualquier escritura, con cualquier paso retirado fuera de
estas observaciones (una instrucción interpretada, otro operador, otra vía) y con
un reinicio. Una interrupción cambia RIP y RSP y necesita un IRET interpretado
para volver.

Qué hace con la prueba (`Cpu::LaplaceCycleMode`):

| Modo | Qué hace |
|---|---|
| Apagado | Nada. El despacho es exactamente el de alpha v1. |
| Solo observa | Prueba y cuenta. Nunca actúa. |
| Activo | Con el bus tomado (otros procesadores corriendo): cede el turno, igual que un PAUSE. Sin bus (el procesador corre solo en su turno y ningún dispositivo avanza): retira de una vez los ciclos completos que caben en el turno, sin ejecutarlos. |

El salto es exacto: el turno ya está acotado por el próximo evento de dispositivo
o temporizador, el estado tras k ciclos es el estado actual y el contador de
instrucciones retiradas avanza exactamente k veces el ciclo. Solo salta con un
ciclo que corrió entero dentro del turno, o que no lee memoria: una cabeza vista
en un turno anterior puede ser previa a una escritura de otro procesador.

El selector está en la pantalla de arranque: «Laplace · Activo / Solo observa /
Apagado». Por omisión, Activo.

## El registro

El diagnóstico trae `laplace`:

- `mode`: `act`, `observe` u `off`.
- `steps`: pasos de la fase por origen: `law` (operadores), `cycle_closed_form`
  (saltos de Laplace), `reuse` (0, sin conectar), `translated`, `interpreted`.
- `cycles`: `snapshots`, `proofs`, `repeated_steps` (pasos ejecutados dentro de
  ciclos probados), `longest_cycle_steps`, `turns_handed_over`,
  `closed_form_answers`, `processors_with_proofs`.
- `waiting`: `turns_handed_over_total` (incluye los PAUSE), `processors_started`,
  `processors_halted`, `idle_host_ns`.

`ether_coverage` añade `laplace_jumped_steps`, y `interpreted_steps` ya no cuenta
los pasos saltados. El panel del procesador muestra dos líneas de Laplace.

## Evidencia

- `x86_laplace_cycle_test` (Mundo X, solo ARM64): cinco programas contra Apagado
  (espera sobre RAM, espera sobre registros, bucle que progresa, bucle que
  escribe, bucle con PAUSE), liberación de la palabra esperada en cada fase del
  ciclo, interrupción en tres bordes de dispositivo, cesión con el bus tomado y
  apagado a mitad de sesión. Bajo qemu-aarch64 pasa entero; 1 M pasos de la
  espera sobre RAM: 289 ms apagado, 0,63 ms activo. Los bucles que nunca se
  repiten cuestan lo mismo dentro del ruido.
- `laplace_board_test` (Prime, solo ARM64): dos vCPU en modo largo que esperan
  cada una su palabra; el AP arranca con INIT/SIPI reales. En turnos
  serializados Activo y Solo observa dejan los dos procesadores exactamente donde
  los deja Apagado, antes y después de liberar cada palabra. Con hilos de
  trabajo, Activo cede turnos y las dos esperas terminan.
- `demonio-laplace` (Mundo X): el demonio lee en XI el periodo del mundo de 16
  celdas y responde t = 10^100 con 16 instantes; tras el evento desconocido
  aprende el ciclo nuevo y responde con 7. El oráculo comprueba los 65536 estados.

## Qué no se sabe

Cuánto tiempo pasa Windows en ciclos así. Los spin locks de Windows usan PAUSE,
que ya cedía el turno. El registro de la próxima corrida lo dirá: si
`repeated_steps` y `closed_form_answers` son pequeños, Laplace no cambia la
velocidad del arranque, solo lo mide.
