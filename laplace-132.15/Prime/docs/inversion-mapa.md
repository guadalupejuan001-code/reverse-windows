# Inversión de la naturaleza computacional: mapa de partida

Estado: **mapa, sin cambios en el motor**. Base: Prime `1fcb583` (Laplace 8), Mundo X `080d65d`.
Mandato: «REVERSE Windows — Inversión de su naturaleza computacional» (versión refinada, 2026-12-09).

Este documento dice, sección por sección del mandato, qué existe ya en el código, dónde, y qué
falta. Se actualiza con cada entrega; al final lleva el mapa de qué rutas viven bajo la
arquitectura nueva y cuáles siguen en ejecución canónica (hoy: todas canónicas).

## 1. Qué existe y dónde

| Mandato | Qué hay hoy | Dónde | Qué falta |
|---|---|---|---|
| §3 CONST / PATTERN | Regla uniforme de 8 bytes por página y por **rango de páginas** (mapa de fronteras), repeticiones periódicas de páginas | `ether_coordinate_field.hpp` (`Boundaries`, `Repetitions`, `prepare_fill`/`commit_fill`) | Rangos que no empiezan o acaban en frontera de página; patrones de periodo distinto de 8 |
| §3 SEED | Fondo por semilla: `ether_seed_word_v1(seed, coordenada)`; página generada | `EtherCoordinateRule::generated()` | Semilla con origen distinto al de la página (SLICE de una semilla) |
| §3 DELTA | Parches por palabra sobre una regla (10 bytes por palabra cambiada) | `EtherStateRam::Patch`, `BasisPage::changes` | DELTA sobre REF o sobre un rango |
| §3 REF | (a) Dos páginas comparten el mismo contenido denso hasta que una escribe; (b) página = desplazamiento dentro del medio inmutable (ISO) | `BasisPage::packed` (shared_ptr), `share_packed`; `BasisPage::media_offset`, `copy_media_page` | Una sola fuente inmutable (el medio de instalación). No hay REF a un registro versionado del QSSD |
| §3 SLICE / CONCAT / TRANSFORM | No existen como formas | — | Todo |
| §3 RAW | Página densa | `BasisPage::packed`, `EtherDensePagePool` | — |
| §3 versión e identidad | QRAM: `write_epoch` por página y `quantum_revision`. QSSD: épocas y árbol persistente. StateBus: versiones inmutables, `publish(next, reason, expected)` con conflicto, historial, marcadores | `ether_state_ram.hpp`; `qssd_disk.hpp` (`Epoch`, `Node`); `qssd/state_bus.hpp` | Una identidad común: hoy cada componente versiona a su manera y no se pueden citar entre sí |
| §4 QRAM por regiones | `fill` de páginas enteras ya es una operación de rango sobre el campo (no recorre páginas sin excepción); copia de regla de una página a otra | `EtherStateRam::fill_field`, `try_copy_compact_page`, `try_copy_to_implicit_page` | El procesador entrega los ceros en ráfagas de ≤64 páginas y la copia de regla solo se intenta si la copia mide exactamente una página; no hay certificados de traducción por intervalo |
| §5 Bus de relaciones | RAM→disco: la escritura lleva la regla de semilla de la página («seed hints»). Disco inmutable→RAM: referencia por página **después** de copiar los bytes | `seeded_dma.hpp`, `QssdNvme::copy_to_prps` (`reference_`), `Cpu::reference_media_transfer` | Disco de lectura/escritura→RAM siempre materializa: registro → bytes en búfer → bytes en RAM. La regla del disco se pierde y la RAM la redescubre después compactando |
| §6 Éter describe | Reconocedores por firma de bytes (4 firmas fijas encajan en ntoskrnl 19041) y dos semigenerales (contador, búsqueda); bloques traducidos de ~4 instrucciones | `x86_cpu.hpp`, `x86_*.inc`, `x86_ether_arm64.inc` | Descripción semántica (entradas, efectos, validez). Experimento local: `experimentos/ciclos/ciclos.py` clasifica ciclos por lo que hacen |
| §7 Laplace | Original: universo XI de 16 celdas, commit `3d29556` del repo mundo-X (JS + QuantumRuntime). En el motor: modo de ciclos `Off/Observe/Act` | `demonio-laplace/` en mundo-X; `Cpu::LaplaceCycleMode` | En la corrida del teléfono (Laplace 3) saltó 0 pasos. No recibe entradas de otros componentes |
| §8 InfiniteCore | Núcleo, sesiones, programa, registro criptográfico | `mundo_x/infinite_*.hpp` | Participación en transformaciones de región |
| §9 Bridge X | Solo en documentos de Mundo X | `deps/mundo-X/docs`, `README.md` | Todo: eventos con versión, índice inverso de dependencias |
| §10 Contrato | `StateBus` cumple captura de versión → validar → publicar para el estado del QSSD | `qssd/state_bus.hpp` | Contrato único para CPU+QRAM+QSSD: conjuntos de lectura/escritura, horizonte, efectos ordenados, coste |
| §11 16 vCPU | 16 vCPU con turno sobre el bus compartido | `c06_motherboard.hpp` | Resolución concurrente por conjuntos de lectura/escritura |
| §13 QSSD→QRAM→CPU | Registros `Raw, Zero, Pattern, Reference, Commit, Seeded` en el disco; árbol persistente con épocas | `qssd_disk.hpp` | La lectura NVMe no pregunta «qué es este bloque»: pide bytes |
| §14 Ceros | Ceros por regla: 72 GiB, 16,5 % de las instrucciones en ~0,5 % del tiempo (teléfono, Laplace 3) | `x86_streaming_zero_loop.inc`, `try_rep_batch`, `ether_memory_block.hpp` | Región completa en una sola transformación conjunta de CPU y QRAM, sin ráfagas por página |

## 2. Por qué lo que existe no gobierna

Cada pieza es un caso especial con su propio formato, descubierto en su propio sitio:

1. El disco sabe que un bloque es cero, patrón o semilla. La memoria sabe representar cero, patrón y
   semilla. Entre los dos solo viajan bytes. En la corrida del teléfono la memoria hizo 4.600 pasadas
   de compactación sobre 1,18 millones de páginas para redescubrir reglas que otro componente ya tenía.
2. La referencia a contenido inmutable existe para una sola fuente (el medio de instalación) y se
   anota después de haber copiado los bytes.
3. Ningún componente puede citar la versión de otro, así que ninguna relación sobrevive a un cambio
   del origen si no es copiando.

## 3. Comprobado en este paso

- Ley del Laplace original como matriz sobre GF(2): 10⁶ generaciones desde `0xA142` dan `0x9104`
  tanto recorriendo como componiendo; 19 cuadrados de matriz y 7 aplicaciones; periodo de la
  órbita 24 (y 24 es también el orden de F en todo el universo de 16 celdas).
  `experimentos/inversion/laplace_gf2.py`. Experimento aislado.
- Conteo de ciclos de ntoskrnl 19041 por lo que hacen: ~580 copian, ~580 rellenan, de ~19.000
  ciclos internos cortos. Estático y aproximado. Experimento aislado.

## 4. Orden de construcción

Mandato vigente: documento refinado + «luz verde» (dominio para toda la máquina, Bridge X desde la
primera integración, Laplace participando, no detenerse tras la primera cadena) + «dimensión
adicional» (reglas de existencia y de evolución, espera como dependencia causal, componentes que
evolucionan solos, autoridad común con resolución distribuida, coste medido de productor a
consumidor, tercera cadena obligatoria).

1. **Dominio común y contrato, dentro de Mundo X.** Hecho (`native/include/mundo_x/state/`):
   `rule.hpp` (nueve formas, valor inmutable, regiones persistentes), `bridge_x.hpp` (eventos e
   índice inverso de dependencias con prioridad), `transformation.hpp` (contrato y `Authority`),
   `immutable_space.hpp` (un espacio de direcciones para todo lo inmutable citables).
2. **Primera cadena, QSSD → QRAM → CPU.** Hecha en la ruta real y probada
   (`tests/rule_transfer_chain_test.cpp`): `QssdDisk::describe` dice qué son los bloques y los valida,
   `EtherStateRam::assign` adopta cada página en su forma nativa, `QssdNvme::transfer_by_rule` lo
   publica por la `Authority` de la máquina (`PcMachine::mundo`). Falta: medirla en el teléfono.
3. **Segunda cadena, ceros por región.** Hecha en Laplace 10 para el ciclo de `nt!KeZeroPages` y
   probada (`tests/zero_region_test.cpp`): una ráfaga es una transformación de procesador y memoria
   (`x86_streaming_zero_loop.inc`, `PcMotherboardC06::set_zero_fill_region`). El límite de ráfaga
   sigue en 64 páginas. `REP STOS` y los demás rellenos siguen por su ruta anterior.
4. **Tercera cadena, espera causal.** Hecha en la ruta real y probada (`tests/causal_wait_board_test.cpp`), versión sin transformación de estado. vCPU esperando → Bridge X registra de qué celda
   depende → avanza el productor → se publica el cambio → la vCPU se reanuda con su regla de
   evolución aplicada. Dato de partida: en el teléfono Laplace tomó 906.990 instantáneas y demostró
   0 ciclos, porque exige que todos los registros vuelvan idénticos (`laplace_observe_retire`,
   `regs != laplace_regs_`) y los ciclos de espera de Windows llevan un contador. Hubo 16.577.870
   turnos cedidos por PAUSE.
5. **Laplace calcula.** Primera ley hecha en Laplace 10 (`docs/laplace-10-evolucion.md`): ciclos de
   registros que cuentan hasta un límite, compuestos desde la descripción de Éter, con el reloj
   exacto. Sigue: la misma ley con efecto en memoria (rellenos y copias como reglas de región).
6. **El compositor de leyes.** Hecho en Laplace 11 (`docs/laplace-11-compositor.md`): forma universal
   de una ley, composición por sustitución, resolución afín y binaria con potencia rápida, salidas
   resueltas con envolvimiento. Las 3.015 leyes de ciclos de un bloque de ntoskrnl quedan
   expresadas; 212 se resuelven; 2.762 esperan el mecanismo de regiones de memoria, que es lo
   siguiente.
7. Productores de leyes para SIMD, punto flotante, dispositivos; vCPU sin turno global.

## 5. Decisiones de diseño tomadas

- Una regla es un valor inmutable compartido: entregarla comparte identidad y versión. No hay
  adaptadores entre componentes; `CoordinateRule` de QRAM y los registros del QSSD son las mismas
  formas `Const/Pattern/Seed` del dominio.
- Una referencia cita (fuente inmutable, desplazamiento). El desplazamiento en el diario del QSSD
  nombra contenido que no cambia mientras el volumen está abierto (el diario solo agrega; la
  compactación es fuera de línea). La ISO ocupa siempre la primera ranura del espacio inmutable,
  así sus desplazamientos no cambian.
- La validación que haría una lectura se hace al describir, leyendo el diario y no una caché:
  un registro dañado nunca se adopta. Si el disco no describe, corre la lectura canónica.
- RAM rechaza una relación mientras una instrucción tiene escrituras retenidas, hay celdas
  cuánticas en el rango o el rango toca una ventana de dispositivo: entonces viajan bytes.
- Los bytes que no cruzaron el enlace no se cuentan como DMA (`rule_read_bytes` aparte de
  `dma_write_bytes`).
- Bridge X no está en el camino de cada escritura: lleva publicaciones de transformaciones y
  dependencias de versión. El siguiente consumidor real es la espera causal.

## 6. Rutas bajo la arquitectura nueva

| Ruta | Estado |
|---|---|
| Lectura NVMe del QSSD hacia QRAM | Bajo la arquitectura nueva (ley `storage_to_memory`), con la ruta canónica como respaldo. Validada en pruebas; sin medir en teléfono |
| Lectura del medio de instalación (USB 3.0, ISO) | Canónica más referencia posterior, como antes; ahora dentro del mismo espacio inmutable |
| Espera de un procesador sobre celdas de memoria (ciclos con PAUSE) | Bajo la arquitectura nueva: Éter describe, Bridge X guarda la dependencia, el procesador no recibe turnos hasta que cambia. Validada en pruebas; sin medir en teléfono |
| Ciclos que cuentan hasta un límite (solo registros, con o sin `prefetch`) | Bajo la arquitectura nueva desde Laplace 10: Éter entrega la ley, Laplace compone k vueltas y retira k × L instrucciones; el reloj sale de lo retirado. Validada en pruebas (ruta interpretada y código traducido real); sin medir en teléfono. 196 lugares en ntoskrnl 19041 |
| Ceros de `nt!KeZeroPages` | Bajo la arquitectura nueva desde Laplace 10: una ráfaga es una transformación de procesador y memoria; un recorrido de tablas por mapeo y una regla por tramo contiguo. Validada en pruebas; sin medir en teléfono |
| Ciclos de registros con cualquier recurrencia afín o binaria y salida resoluble | Bajo la arquitectura nueva desde Laplace 11: la ley sale de componer las de sus instrucciones. Validada en pruebas (ruta interpretada y código traducido); sin medir en teléfono |
| Otros rellenos, copias, ejecución de instrucciones | Canónicas. Desde Laplace 11 sus leyes ya se expresan en la forma universal. Siguiente paso propuesto: la ley de evolución con efecto en memoria (relleno = `Rule::pattern`, copia = `Rule::ref`), que jubila los reconocedores por firma |

## 7. Diseño de la tercera cadena (espera causal)

Por qué Laplace no demostró nada en el teléfono (código, no hipótesis): `laplace_observe_retire`
abandona si entre dos retiros hubo una instrucción fuera de los bloques traducidos
(`!continuous`), y PAUSE la ejecuta el intérprete; y si los registros difieren al volver a la
cabeza lo trata como «ciclo que progresa». Los ciclos de espera de ntoskrnl 19041 (140 ciclos
cortos con PAUSE y sin llamadas, 98 formas) son de dos familias:

- `pause | mov eax,[celda] | test eax,eax | jne cabeza` — sin contador;
- `inc ebx | test [máscara],ebx | je aviso | pause | mov eax,[celda] | test eax,eax | jne cabeza`.

Ley que Éter puede entregar sin fotografiar (su IR `ether_arm64::Block`/`Instruction` ya tiene la
semántica): el ciclo que vuelve al PAUSE no escribe memoria, solo lee celdas cuya dirección no
depende de registros que el ciclo cambia, y sus salidas dependen de esas celdas o de un contador.

Mecanismo v1 (exacto sin transformar estado): al retirarse un PAUSE, Laplace pide a Éter la ley
del sitio (se guarda por dirección, con los bytes del ciclo como condición de validez). Si es una
espera pura, la vCPU queda estacionada con sus dependencias (dirección física, ancho, valor) en
Bridge X con prioridad `Unblocks`; no recibe turnos. Se reanuda por: cambio de una celda,
interrupción pendiente para esa vCPU, u horizonte máximo. Equivale a que la vCPU no fue
planificada entre dos instrucciones, que es un orden legal; registros, banderas y contador de
instrucciones no se tocan. Lo que se evita: una iteración y un relevo de turno por cada ronda.

Pendiente de leer antes de tocar: el estacionamiento de procesadores detenidos del tablero
(`refresh_parked_processors`, `poll_parked_processors`, `wake_pending_` en `c06_motherboard.hpp`)
y la entrega de `pause_yielded` (`pc_machine.hpp:478`).

Siguiente paso sobre esta base: contabilizar las iteraciones omitidas con la ley de evolución
(contador += k·δ, instrucciones += k·L, banderas recalculadas por la ALU del propio motor), para
los ciclos donde el contador decide una salida.
