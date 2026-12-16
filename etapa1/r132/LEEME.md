# REVERSE Windows 132.15: qué se probó, qué se corrigió y qué queda abierto

Entrega revisada: rama `laplace/132.15-carriles-16`, commit `294a23f8f5ee7027ad35e915e80169224d5b560f`.
La entrega se midió solo en x86 con el JIT ARM64 apagado y no traía APK. Todo lo de abajo
se ejecutó en CI (`.github/workflows/reverse-132-15.yml`) en x86 y en ARM64 real con el JIT activo.

## La APK

| | |
|---|---|
| Versión | `1.0.0-132.15-laplace.carriles16.2` (versionCode 132) |
| Fuentes | Prime `d31d87626c6f4b1ce613542001c688ef55c0a6b5`, Mundo X `e04afd0fa3f16723a3da96ed2d4cc75e0c3eef41` |
| Corrida | 49796945612 |
| SHA-256 | `90e0045a96acb0a811f8419a4f069e83834912c998e1f577537f19791dd41e72` |
| Emulador Android | `APK_132_PASS diagnostic=11/11 laplace_rows=5 crashes=0` |

`integrar.sh` reconstruye esas dos fuentes a partir de la entrega: aplica `motor.patch` como un
commit de Mundo X, lo fija en `config/dependencies.lock.json` y aplica `pruebas.patch`. Autor y
fechas son fijos, así que los dos identificadores salen iguales en cualquier máquina.
La CI firma con una llave descartable: cada corrida produce una firma distinta.

## Error del motor corregido

**XCHG entre registros sacaba al procesador de su carril.** El carril de RAM mandaba al bus toda
instrucción `XCHG` (opcodes 86 y 87). Solo la forma con memoria es un LOCK implícito. Un bucle con
`XCHG` entre registros dejaba el carril en cada vuelta. El resultado del invitado era exacto; se
perdía tiempo.

| Mismo bucle, 16 vCPU | Antes | Después |
|---|---:|---:|
| Salidas al bus, 2.000 vueltas (x86) | 5.840 | 32 |
| Tiempo, 20.000 vueltas (x86) | 716 ms | 370 ms |
| Tiempo, 1.000 vueltas (ARM64 bajo qemu) | 6.116 ms | 445 ms |

La decisión pasó al manejador de `XCHG`, después de leer ModRM y antes de escribir nada. La forma
con memoria sigue yendo al bus. `fuzz_lanes xchg` falla sin el parche y pasa con él.
No se midió cuántas veces lo usa Windows en el teléfono; el contador `escalations` de los carriles lo dirá.

## Pruebas desactualizadas, corregidas

El motor hacía lo correcto y la prueba esperaba el comportamiento anterior.

| Prueba | Esperaba | El motor hace |
|---|---|---|
| `c06_motherboard_guest` (fallaba en ARM64) | que el operador de contador retirara solo el bucle DEC/JNZ | en ARM64 un turno que acaba entre DEC y JNZ pasa al bloque traducido, cuya proyección de registros también lo retira en forma cerrada (12.244 de 12.262 pasos) |
| `VmBusPolicyTest` (nadie la corría) | ventanas de 15 s | `WINDOW_NS` es 250 ms y la caída se juzga en `WATCH_NS` |
| `pc_memory_fabric` | choque de páginas con 512 páginas de RAM | la tabla de versiones tiene 2.048 casillas: la primera página que choca con la 0 es la 2.080 |
| `declared_identity` | detener la máquina al leer un MSR ausente | lanza #GP(0), como un procesador real |
| `c09r1_stage4_x87` | fallo visible con el control de precisión reservado PC=01 | redondea a 64 bits como PC=11, como los procesadores Intel |
| `diagnostic_session_snapshot` | `of_them` pegado a `resolved_by_law_steps` | las cuentas de la 132.10 van en medio |
| `evolution_law` (fallaba en ARM64) | que nada tocara los bytes que siguen al bucle | el director de Laplace prueba la instrucción siguiente; en ese banco no hay IDT y el fallo quedaba puesto. Con el fallo limpio (ARM64 bajo qemu, semilla 0x2b): 582 de 600 bucles entran y 45 los responde la ley |
| `x86_ether_jit_safety`, `x86_laplace_cycle` | `std::mutex` | el bus es `cosmic_pc::BusMutex`: no compilaban desde ese cambio |
| `x86_ether_jit_safety` (ARM64) | que `NEG` quedara fuera del bloque traducido, y que nada retirara la instrucción desconocida dentro del despacho | Éter traduce `NEG`; el director de Laplace retira esa instrucción en el mismo despacho. La prueba aparta al director, usa `XCHG` y añade una etapa que compara al director con el intérprete: 1.035.122 comprobaciones |
| `laplace_family_diagnostic` (ARM64) | `CALL` y `RET` como fronteras de despacho, y al director fuera | Éter lee `CALL` y `RET`; la frontera que queda es `RET imm16`. Se añade la comprobación de que el retiro del director conserva su causa |

`lab_engine` no compilaba: la entrega trae la prueba del Laboratorio de instrucciones y
`tools/laboratorio/`, pero no las dos cabeceras que la prueba incluye (`lab_engine.hpp` y
`lab_programs.hpp`). Se restauran tal como están en el parche del Laboratorio (rama
`ci/laboratorio-mundo-x`, commit `6bda4c0`); compilan contra el motor de la 132.15 sin tocar nada y
la prueba pasa en x86 y en ARM64 bajo qemu: seis programas, tres modos, mismo resultado y mismos
pasos. La parte de la app del Laboratorio (`LabActivity`, `LabNative`, `lab_native.cpp`) tampoco
está en la entrega y no se añadió.

Además `x86_ether_arm64.hpp` incluía `<cstring>` solo en ARM64 y `x86_laplace_terminal.hpp` lo usa en
todo anfitrión: `x86_ether_cache_abi` no compilaba en x86.

Las correcciones que tocan solo pruebas van en `pruebas-mundo-x.patch` y `pruebas-prime.patch`
(`integrar.sh --pruebas`). Los trabajos de pruebas las aplican; la APK se compila sin ellas.

## Evidencia

| | x86 | ARM64 real (JIT activo) |
|---|---|---|
| Banco de la 132.15 | 9 de 9 | 9 de 9 |
| Fuzzing de los carriles, entrega | 1.278.870 pruebas, 0 diferencias | 696.980 pruebas, 0 diferencias |
| Fuzzing de los carriles, árbol integrado | 204.180 pruebas, 0 diferencias | 1.006.860 pruebas, 0 diferencias (96.779 corridas de placa, 399.163 olas conjuntas) |
| Batería del JIT de Mundo X | no aplica | `PRIME_C03_ARM64_PASS` |
| Pruebas Java de anfitrión | 12 de 12 | |
| Suite CTest (197), antes de las correcciones de pruebas | 183 correctas | 185 correctas |
| Suite CTest (197), corrida 49810139818 | 189 correctas, 7 no aplican, 1 abierta | 192 correctas, 1 no aplica, 4 abiertas |
| Suite CTest (197), corrida 49843964090 | **190 correctas, 7 no aplican, ninguna falla** | 193 correctas, 1 no aplica, 3 abiertas |

El fuzzer (`fuzz_lanes.cpp`) compara cada ola de `try_joint_law`, `try_joint_frontier` y los rellenos
MOVAPS/MOVNTDQ con el intérprete paso a paso: registros, RIP, banderas, XMM y los 4 MiB de RAM.
Los modos `board` y `boardjit` comparan la placa completa con cada vCPU sola.

La «regresión» del 27,93 % con coordinador fijo no viene del código: los parches de A a B no
tocan el camino de una sola CPU, B ya iba un 27,5 % más lento antes de la primera ola conjunta
(`attempts=0`) y su CPU de proceso fue menor que su reloj (363 s contra 405 s).

## Abierto

En x86 no queda ninguna. En ARM64 quedan tres, ninguna con un resultado mal calculado:

| Prueba | Diagnóstico |
|---|---|
| `laplace_board` | con hilos, Laplace demuestra el ciclo de espera en el carril de RAM pero no puede ceder el turno. Ver abajo |
| `ci_mulsub32_smp` | una configuración que la app no usa. Ver abajo |
| `smp_guest` | «IPI must observe the scan within its normal turn». Falló dos veces dentro de `ctest -j4` (una en x86, una en ARM64) y 0 de 300 veces ejecutada sola (150 en cada arquitectura): exige un plazo de turnos que la carga del anfitrión puede romper |

### Laplace y los carriles de RAM no están conectados

`laplace_board` solo corre en ARM64 (en x86 se omite), así que la entrega nunca la ejecutó. Su parte
con hilos pide que Laplace actúe mientras dos procesadores esperan en un bucle sin `PAUSE`. En la
corrida 49843964090 falló 299 de 300 veces: «no Laplace action while both waited».

La causa: `laplace_answer_cycle` cede el turno solo si quien llama le pasa `yield_turn`. El camino
del bus lo pasa (`run_secondary`); el carril de RAM llama a `try_ether_arm64_block(grant, &held,
deadline, nullptr)`. Un procesador que espera leyendo RAM vive en su carril, así que Laplace prueba
el ciclo y no puede hacer nada con la prueba. La misma prueba, en ARM64 bajo qemu, cambiando solo
los carriles:

| | Turnos cedidos | Saltos en forma cerrada | Ciclos demostrados |
|---|---:|---:|---:|
| Con carriles (como está) | 0 | 2 a 10 | 32.204 a 32.220 |
| Sin carriles | 541 a 669 | 435 a 494 | 1.520 a 1.576 |

Los pocos saltos con carriles vienen de turnos en serie; la prueba pasa cuando ocurre alguno
(las dos primeras corridas de la suite en ARM64, y qemu) y falla cuando no (las dos últimas).

En el teléfono esto significa que, con hilos, la respuesta de Laplace a los ciclos de espera sin
`PAUSE` no se aplica: el procesador sigue girando en su carril. No cambia ningún resultado.

No se conectó aquí porque es una decisión de planificación con dos caras: detener el carril en la
prueba y dejar que el camino del bus ceda el turno hace que cada procesador en espera tome el bus
una vez por turno, y mientras alguien tiene el bus los demás carriles se detienen. Hacerlo bien
(ceder desde el carril y aparcar al procesador con su espera causal) hay que medirlo arrancando
Windows en el teléfono.

### La fila CI con los pares dormidos

`ci_mulsub32_smp` prueba el registro conjunto **sin** la aritmética de Laplace. La app siempre la
pone (`set_law_composer(nivel >= compositor, true)`: el segundo argumento activa `laplace_arithmetic()`
en todos los niveles), así que esa configuración no existe en el teléfono. La que sí usa la prueba
`laplace_ci_smp`, que pasa en x86 y en ARM64.

En esa configuración, y solo en ARM64, los bloques traducidos se quedan toda la fila: el encadenado
devuelve al despachador la cabeza de Laplace y la entrada de potencia, no la forma del bucle. Con los
pares dormidos el procesador recibe turnos de 32 pasos en vez de concesiones de 4.096. El resultado es
exacto. `MUNDO_X_ETHER_CHAIN_CI_HANDOFF=1` es el experimento de los autores que devuelve también la
forma; su documento lo deja apagado «hasta disponer de evidencia nativa suficiente».

`medir-fila-ci.sh` compila el mismo invitado y el mismo oráculo de esa prueba de cuatro maneras y
mide el tiempo del despacho. En ARM64 real (Neoverse-N2, corrida 49832298014), 6.224.196 pasos,
mediana de 9 rondas alternadas, mismo estado final en las 108 ejecuciones:

| | En serie | Con hilos | Pasos traducidos (en serie) |
|---|---:|---:|---:|
| Registro conjunto, encadenado por omisión | 478,6 ms | 305,4 ms | 5.732.028 |
| Registro conjunto, devolviendo la fila | 29,0 ms | 29,1 ms | 132.027 |
| Registro conjunto, sin bloques traducidos | 51,0 ms | 51,1 ms | 0 |
| Aritmética de Laplace (la app), por omisión | 28,0 ms | 28,1 ms | 136.123 |
| Aritmética de Laplace, devolviendo la fila | 27,0 ms | 28,2 ms | 132.027 |
| Aritmética de Laplace, sin bloques traducidos | 32,0 ms | 33,0 ms | 0 |

El reloj resuelve 1 ms. Dos conclusiones:

- **En la configuración de la app no hay nada que ganar**: 28,0 ms contra 27,0 ms, dentro de la
  resolución. Es la evidencia nativa que el documento de los autores pedía para su experimento.
- **En el registro conjunto, el encadenado por omisión es 16,5 veces más lento** que devolver la
  fila, y 9,4 veces más lento que no traducir nada. Eso es lo que la prueba abierta detecta.

No se cambió el motor. Devolver la forma del bucle al despachador también devuelve cualquier bucle
de 51 bytes cerrado por `JNE`, que sin ser la fila verificada pasaría a ejecutarse una vuelta por
despacho: es una decisión de diseño de Mundo X para una configuración que la app no selecciona.
El trabajo `fila-ci` repite la medida en cada corrida (artefacto `r132-fila-ci`).

## Repetir

```
python3 -B preparar.py --destino W        # en laplace-132.15/ de la entrega
bash etapa1/r132/integrar.sh W            # fuentes de la APK
bash etapa1/r132/banco.sh W               # banco
bash etapa1/r132/campana.sh W/lab 600     # fuzzing, 600 s
```
