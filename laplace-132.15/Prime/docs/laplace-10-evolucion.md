# Laplace 10: Laplace calcula

Versión `1.0.0-alpha.1-laplace.10` (99). Rama de Prime `laplace/v10-evolucion`, rama de Mundo X
`evolucion/v1`. Parte de Laplace 9 (`docs/laplace-9-inversion.md`) y cumple el mandato de
`docs/laplace-10-mandato.md`.

## 1. Qué cambia

### 1.1 Una ley para los ciclos que cuentan hasta un límite

Hasta Laplace 9, Laplace fotografiaba estados y esperaba verlos repetirse: en el teléfono tomó
906.990 fotos y no demostró ningún ciclo. Ahora no observa: **compone la ley que Éter ya entrega**.

Éter describe un bloque que vuelve a sí mismo como una lista de operaciones. Si esas operaciones son
solo movimientos, sumas y restas entre registros, y el bloque termina comparando un registro contra
un límite que no cambia (`CMP` y salto condicional hacia atrás), el estado tras k vueltas es un
polinomio en k y el número de vueltas sale de una división:

- `x86_ether_arm64.hpp`, `RegisterStateVector::build_compare_exit`: reconoce la ley en la descripción
  de Éter (no en bytes). Acepta el límite a la derecha o a la izquierda del `CMP`, en registro o
  literal; comparaciones de 8, 16, 32 y 64 bits; salidas por `jb, jae, jne, jbe, ja, jl, jge, jle, jg`.
- `leading_taken`: cuántas vueltas seguidas toman el salto, en aritmética módulo 2^ancho. Nunca
  responde de más: si el contador da la vuelta al anillo, responde solo hasta el límite y la vuelta
  siguiente se ejecuta normal y decide de verdad.
- `project_exit`: estado de todos los registros tras k−1 vueltas. La última vuelta la ejecuta el
  procesador (el intérprete o el código traducido), así que la comparación, las banderas y el salto
  finales son los suyos.

Condición de validez (por qué es exacto): cada registro se escribe a un solo ancho y nadie lo lee más
ancho de lo que se escribe. Entonces, para cada ancho, los bits bajos de los registros evolucionan
por un mapa afín módulo 2^ancho; si la tercera diferencia es cero en el estado actual, lo es en todas
las vueltas siguientes. Una escritura de 32 bits borra la mitad alta y una de 8 bits conserva el
resto: una lectura más ancha de cualquiera de las dos no sería afín, y se rechaza al construir la ley.

Vive en las dos rutas: la interpretada (`Cpu::try_state_vector_batch`) y la traducida
(`Cache::Entry::run_state_vector`, la que usa el código de Windows). Si el paso del contador es un
literal, un ciclo al que le quedan pocas vueltas se descarta con una división, sin componer nada: no
hay observación improductiva.

### 1.2 Éter entrega `prefetch` y el NOP largo como «nada que hacer»

`PREFETCHNTA/T0/T1/T2 m8` y `NOP r/m` (`0F 18 /0-3`, `0F 1F /0`, y el NOP de dos bytes `66 90`) son
avisos: el procesador decodifica el operando y no toca nada. El intérprete ya los retiraba así. Éter
no los describía y cortaba el bloque. Ahora los entrega como instrucción vacía, con su longitud. Las
codificaciones que el intérprete rechaza (operando registro en `prefetch`, grupos reservados) siguen
con el intérprete.

Consecuencia: el ciclo `prefetchnta [rax]; add rax,40h; cmp rax,rcx; jb` de ntoskrnl pasa a ser un
ciclo de solo registros y cae bajo la ley de 1.1.

### 1.3 El tiempo (contrato pedido por X), verificado en el tablero

Laplace no escribe ningún reloj. Los pasos que responde se retiran con `retire_guest_work(k × L)`,
igual que si se hubieran ejecutado; la última vuelta la retira su propia ejecución, así que nada se
cuenta dos veces. El número de vueltas nunca pasa del presupuesto que el tablero le dio a ese
procesador, que es el mismo que recibe el código traducido: Laplace no abre ninguna forma nueva de
cruzar un evento.

El tablero tiene **dos relojes**, y la respuesta es distinta en cada uno
(`c06_motherboard.hpp`, `advance_batch`, `sync_active_clock`, `limit_to_guest_work`):

1. **Reloj por instrucciones** (sin `enable_active_clock`; pruebas y firmware). El tiempo sale solo
   de lo retirado: TSC, temporizador LAPIC, HPET, PIT y PM avanzan `pasos / razón`, con su fase y su
   resto. El presupuesto termina exactamente en el próximo borde de temporizador. Aquí lo pedido se
   cumple al pie de la letra: el TSC avanza exactamente lo que habría avanzado ejecutando.
2. **Reloj alimentado por el anfitrión, frenado por el reloj de trabajo** (el de la app:
   `enable_active_clock` + `enable_work_clock(32.000.000)`). **Esta ruta sigue viva; no fue
   sustituida.** El tiempo de Windows es el tiempo real del teléfono, y nunca más que el trabajo
   retirado (32 millones de instrucciones pagan un segundo; se guardan hasta 10 ms de crédito y el
   resto se descarta). Todos los relojes avanzan juntos, del mismo tramo, en `sync_active_clock`.
   Aquí el TSC **no** salta lo que «habría tardado» el ciclo: Windows ve que el ciclo terminó rápido,
   como en un procesador más veloz. Lo que Laplace garantiza en este modo es que sus instrucciones
   cuentan como trabajo exactamente una vez, y que el tiempo no corre por delante ni del teléfono ni
   del trabajo. No es reproducible bit a bit entre corridas, con Laplace o sin él, porque depende
   del reloj del teléfono.

Decisión abierta para X (§7): pasar la app al reloj por instrucciones daría tiempo exacto y
repetible, pero cambia cuándo llegan todas las interrupciones de Windows y solo se puede validar
arrancando en el teléfono.

Pruebas:
- `x86_evolution_law_test.cpp`, `time_contract`: ciclo de 150.000 instrucciones, una interrupción a
  mitad en cuatro instantes, y `RDTSC` al final. Con la ley, sin la ley e instrucción por
  instrucción: misma instrucción, mismos registros, mismo reloj.
- `tests/evolution_time_board_test.cpp`, en la placa real con el temporizador LAPIC periódico dentro
  de un ciclo de 600.000 instrucciones. Reloj por instrucciones: 15, 48 y 1 interrupciones según el
  periodo, en los mismos puntos del ciclo, mismo TSC y mismos pasos en las tres máquinas, con el
  99,9 % del ciclo respondido por la ley. Reloj del anfitrión con reloj de trabajo: pasos
  acreditados = pasos retirados (600.007 = 600.007), tiempo concedido ≤ tiempo del anfitrión y ≤
  trabajo pagado, con la ley y sin ella.

### 1.4 Ceros por región (segunda cadena del mandato)

El cuerpo de `nt!KeZeroPages` pone a cero un rango con un ciclo. El operador volvía a reconocer ese
ciclo para cada página de 4 KiB: leer y comparar sus bytes, recorrer las tablas de páginas, todas las
guardas, y una orden a la memoria por página. Ahora, dentro de la misma ráfaga:

- reconoce el ciclo una vez;
- recorre las tablas de páginas una vez por mapeo (una página grande de 2 MiB cubre 512 páginas con
  una sola entrada: la siguiente página sigue a la anterior, con los mismos permisos y los mismos
  bits de accedido y sucio);
- conserva, página por página y en el orden del ciclo, las guardas contra tablas de páginas, contra
  el código del propio ciclo y contra celdas coherentes; la región termina antes de la primera
  página que falle una, y el intérprete sigue desde ahí;
- entrega cada tramo físicamente contiguo a la memoria como una sola regla (`MemoryFabric::fill`),
  no como páginas.

Registros, banderas y pasos retirados son los mismos; el límite de la ráfaga (64 páginas) y su
presupuesto no cambian. `x86_streaming_zero_loop.inc`, `PcMotherboardC06::set_zero_fill_region`.

### 1.5 El interruptor

Botón «Mundo X» de la app, nivel nuevo y por defecto: **3 · Lo anterior y Laplace calcula**. En los
niveles 0 a 2 la máquina se comporta como Laplace 9.

Diagnóstico, sección `mundo_x_state.evolution`: `counting_loops_answered`, `steps_not_executed`,
`processors`, `not_answered` (por qué un ciclo bajo la ley no se respondió: `few_rounds_left`,
quedaban o se concedieron pocas vueltas; `not_a_fixed_step`, los registros no avanzan a paso fijo),
y `zero_regions` (`regions`, `region_pages`, `largest_region_pages`, más las ráfagas y su tiempo
muestreado). Los ciclos respondidos también se suman en `laws.evolution`. Telemetría en
pantalla: filas «Laplace calcula» y «Ceros por región».

`mundo_x_state.resolution` es la cuenta única de quién resolvió qué: `governed_steps` (todo lo
retirado), `resolved_by_law_steps` (lo que una ley respondió sin ejecutar: `counting_loops` y
`zero_regions`), `resolved_otherwise_steps` (código traducido, intérprete y operadores anteriores,
que tienen sus propias secciones), `joint_transformations` (procesador con memoria, disco con
memoria), `turns_not_taken_while_parked`, `invalidated` e `infinitecore_in_these_laws`, que hoy es 0
y se dice. Las regiones de ceros también se suman en `laws.region_assign`.

## 2. Decisiones de diseño

- **La última vuelta siempre se ejecuta.** Así las banderas y el salto no se calculan dos veces de
  dos maneras; cuesta una vuelta y quita toda una clase de errores.
- **Mundo X no recibe una llamada por ciclo.** Una evolución de registros no tiene dependientes a
  quienes avisar. Cada procesador lleva su cuenta y el diagnóstico la suma (autoridad común,
  resolución distribuida; Bridge X no se vuelve intermediario de cada operación).
- **Umbrales.** Ruta traducida: 32 vueltas; ruta interpretada: 4. Son los que ya usaba la ley de
  cuenta atrás. No hay medición en teléfono de un umbral propio para la ley nueva.
- **No se subió el límite de la ráfaga de ceros** (64 páginas). Subirlo a 512 es posible, pero cambia
  cuánto tiempo retiene el bus un procesador y eso solo se puede validar arrancando Windows.

## 3. Lo que no se hizo, y por qué

- **3.2 Esperas con contador.** Un procesador estacionado ya no gasta turnos. Avanzarle el contador
  solo cambiaría cuándo Windows avisa de una espera larga; no ahorra tiempo. Sin una medición que lo
  pida, no se toca.
- **3.4 Bridge X desde el origen de la escritura.** Hoy el planificador mira hasta cuatro celdas por
  procesador estacionado en cada pasada. Emitir desde la escritura exige una consulta en cada
  escritura de RAM, incluidas las del código traducido, que escribe directo en la página residente.
  Es tocar la ruta más caliente de la máquina para ahorrar una lectura que no se ha medido. Queda
  para cuando el diagnóstico de Laplace 9 o 10 en el teléfono (`polls_while_parked`,
  `told_by_bridge_x`) muestre que pesa.

## 4. Alcance medido

Conteo estático sobre ntoskrnl 10.0.19041 con el decodificador real de Éter
(`experimentos/leyes/`, local; el PE lo pone X y no se redistribuye). De 21.269 saltos cortos hacia
atrás:

| Qué es | Lugares |
|---|---|
| Éter no lo describe entero como un bloque | 18.254 |
| Descrito, pero no es un ciclo que vuelva a sí mismo | 1.287 |
| Ciclo de un bloque que lee o escribe memoria (lo corre el JIT) | 1.486 |
| Ciclo de solo registros, sin ley (desplazamientos: recorren 4 niveles) | 46 |
| Ley anterior (cuenta atrás, resta e incremento) | 2 |
| **Ley nueva: cuenta hasta un límite** | **194** |

De esos 194, 185 llevan un `prefetch` dentro: existen como ciclos de registros solo porque Éter ahora
lo describe. Antes de Laplace 10 había 2 lugares con ley; ahora 196.

Es un conteo de lugares, no de tiempo. En la corrida del teléfono con Laplace 3, `prefetch` era menos
del 0,7 % de las instrucciones interpretadas. La expectativa honesta es que esta ley, en la fase de
arranque medida, mueva menos del 1 % de las instrucciones. Los ceros por regla ya eran ~0,5 % del
tiempo. **Laplace 10 no promete un arranque visiblemente más rápido**: deja a Laplace calculando de
verdad, con el reloj exacto, y deja medido dónde no está el tiempo.

Dónde sí está (vCPU 0, teléfono, Laplace 3): código traducido 47 %, intérprete 21 %, intentos de
lote fallidos 13 %, resto del bucle 15 %. Los ciclos que pesan leen y escriben memoria. El siguiente
paso con sentido es llevar la ley a esos ciclos: un ciclo que cuenta y guarda un valor que no cambia
es una asignación de región (`Rule::pattern`), y uno que copia es una referencia (`Rule::ref`). Eso
une la ley de evolución con el dominio de reglas y jubila los reconocedores por firma de bytes.

## 5. Pruebas

| Prueba | Qué compara |
|---|---|
| `reverse_windows_evolution_law` | Forma de la ley; `prefetch` y NOP; respuestas conocidas (1.000 y 1.000.000 de vueltas, corte por presupuesto); contrato de tiempo; diferencial de ciclos aleatorios contra pasos sueltos en la ruta interpretada y, en ARM64, con el código traducido real |
| `reverse_windows_zero_region` | El mismo invitado instrucción por instrucción y por región: marcos dispersos, páginas grandes, bits de accedido y sucio sin poner, presupuestos que cortan en cualquier punto. Registros, banderas, pasos, memoria, vecinos y tablas de páginas |
| `reverse_windows_evolution_time_board` | En la placa real con el temporizador LAPIC periódico dentro del ciclo: reloj por instrucciones (igualdad exacta de tres máquinas) y reloj del anfitrión con reloj de trabajo (invariantes) |
| `reverse_windows_zero_fill_burst` | Cuarto horario «región» en el tablero con 16 procesadores, igual a la referencia |
| `reverse_windows_diagnostic_session_snapshot` | Niveles 0 a 3 y la sección `evolution` |

Mutaciones locales: siete defectos sembrados en la ley (límite corrido en uno, sin tercera
diferencia, contador leído más ancho, signo, fuente más ancha, condición sin reflejar, salto por
encima del límite) y cinco en la región (contigüidad supuesta, tramo sin escribir, página ajena en el
tramo, una vuelta de más, presupuesto ignorado). Las doce pruebas los detectan.

## 6. Frente a «Laplace, autoridad universal de resolución»

El documento de X pide que toda transición de la máquina quede bajo un contrato único de Laplace
(estado, leyes, entradas, horizonte), con Bridge X entregando las condiciones de todos los
componentes y el JIT subordinado. Lo que hay y lo que no:

| Punto del documento | En Laplace 10 | Falta |
|---|---|---|
| Éter entrega leyes, no recorrido | Sí para ciclos de registros que cuentan, `prefetch`/NOP y esperas (Laplace 9) | Leyes con efecto en memoria; el resto de bloques |
| Laplace hace efectivo el resultado, sin volver a ejecutar | Sí: el estado calculado es el estado; solo la última vuelta se ejecuta | — |
| Horizonte causal | El presupuesto del tablero, que termina en el próximo evento | Horizonte propio de Laplace, con dependencias de Bridge X |
| Tiempo resuelto conjuntamente | Verificado en los dos relojes (1.3) | Decisión sobre el reloj de la app |
| Un solo contrato para ceros, registros, disco y esperas | Una sola cuenta (`resolution`) y las leyes de `transformation.hpp`; cada mecanismo sigue con su propia entrada en el despacho | El contrato único en el despacho: una sola puerta por la que pase toda transición, también la canónica |
| Bridge X con las condiciones de todos los componentes | Dependencias de esperas y lecturas de disco | Dispositivos, GPU, temporizadores, entradas |
| InfiniteCore en la resolución | No participa en estas leyes (`infinitecore_in_these_laws: 0`) | Todo |
| 16 vCPU, una realidad | Sin cambios: las leyes usan el mismo turno y el mismo bus que el código traducido | Resolución concurrente por conjuntos de lectura y escritura |
| Pruebas diferenciales contra lo canónico | Cada ley aceptada las tiene (§5) | Pruebas de arranque de Windows: aquí no hay ISO |

Laplace 10 **no** es la autoridad universal. Es la primera ley general que Laplace calcula desde lo
que Éter describe, con el tiempo verificado y una cuenta que no le atribuye trabajo ajeno.

## 7. Lo que le toca decidir a X

- Reloj de la app: seguir con el reloj del teléfono frenado por el trabajo (validado en el
  teléfono), o pasar al reloj por instrucciones (exacto y repetible, sin validar en arranque).
- Siguiente ley: rellenos y copias como reglas de región (une evolución y dominio de reglas), o
  primero la puerta única del despacho.

## 8. Lo que no se sabe

- Windows no se puede arrancar en este entorno (no hay ISO). Nada de esto está medido en el teléfono.
- Cuántas veces se ejecutan en un arranque los 196 lugares con ley.
- Si Windows pone a cero sus páginas de 4 KiB a través de mapeos grandes o pequeños: de eso depende
  cuánto baja el coste por página. El diagnóstico nuevo lo dirá (`largest_region_pages`).
