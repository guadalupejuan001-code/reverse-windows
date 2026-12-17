# Laplace 11: el compositor de leyes

Versión `1.0.0-alpha.1-laplace.11` (100). Prime `laplace/v11-compositor`, Mundo X `compositor/v1`.
Parte de Laplace 10 (Prime `bc6e42e`, Mundo X `4bb54d7`, CI 48449711395), que se conserva entero como
referencia de regresión. Mandato: «Laplace 11 — compositor universal de leyes» y sus dos precisiones
(el compositor nace universal; compatibilidad absoluta).

## 1. Qué es

Hasta Laplace 10, cada ley que Laplace sabía resolver estaba escrita a mano: una forma de ciclo, un
reconocedor. Laplace 11 cambia la raíz: **las instrucciones declaran su ley, las leyes se componen
solas, y lo que se resuelve es la ley compuesta**. Nadie le enseñó `A = A + B; B = B + 1`: lo deduce
de la ley de `ADD` aplicada dos veces, y lo sigue deduciendo si se cambian los registros, el orden,
las constantes o el ancho.

Tres piezas, en Mundo X:

| Pieza | Archivo | Qué hace |
|---|---|---|
| Forma universal de una ley | `native/include/mundo_x/laplace/law.hpp` | Lugares del universo, grafo de expresiones compartidas con tipos, composición por sustitución |
| Matemática de resolución | `native/include/mundo_x/laplace/algebra.hpp` | Mapas afines módulo 2^64 y mapas binarios sobre GF(2), con potencia rápida; solución de salidas |
| Resolución de una ley repetida | `native/include/mundo_x/laplace/plan.hpp` | Analiza la ley compuesta, decide cómo evoluciona cada lugar y responde cuántas vueltas y con qué estado |

Y la entrega de leyes desde Éter: `pc-android/native/x86_laws.hpp`. No hay otro decodificador: cada
`Instruction` que Éter ya decodifica declara su ley, y la ley de un bloque es
`T = Iₙ ∘ … ∘ I₁`, hecha por el compositor.

### 1.1 La forma nace universal

Un **lugar** es cualquier celda con nombre del universo: `Space` tiene `Register, Flags, Vector, Float,
Control, Memory, Storage, Video, Device, Time, Event`. Una **ley** dice qué deja en cada lugar que
escribe, qué guarda en memoria y en qué orden, qué lee de memoria, si su salto final se toma, qué
efectos arquitectónicos puede tener (fallo de página, dispositivo, lectura de reloj, serialización,
interrupciones) y cuánto trabajo del invitado representa.

Los valores son vectores de bits con ancho en un **grafo compartido** (cada expresión existe una
vez): aritmética modular, booleanas, desplazamientos y rotaciones, extracción y composición de bits,
extensión, comparaciones, selección condicional, lectura de memoria y **operación opaca**. Una
operación cuyo significado todavía no está escrito bit a bit (banderas de una rotación, SIMD, punto
flotante, un registro de dispositivo) sigue siendo una ley: un nodo opaco con sus operandos y su
ancho conserva sus dependencias exactas, y esa ley se resuelve por la vía canónica. Lo que no se
puede expresar marca la ley como incompleta: es una barrera, nunca una suposición.

Añadir una familia (SIMD, x87, GPU, un dispositivo) es escribir quién produce sus leyes y, si lo
hay, su mecanismo de resolución. La forma, la composición y el plan no se tocan.

### 1.2 Composición

`Composer` construye por sustitución: cada operación lee el valor actual de sus lugares y deja
valores nuevos; `then()` compone una ley entera. El grafo simplifica al construir (constantes,
identidades, `x−x`, `x⊕x`, cadenas de literales, extraer de lo concatenado). Una lectura de memoria
ve la última escritura cuando es a la misma dirección y ancho; si no, lee «la memoria después de
tantas escrituras», de modo que el orden queda exacto. Hay presupuesto de nodos y de profundidad:
al pasarlo, la ley se abandona y el bloque corre como siempre.

### 1.3 Resolución

`Plan::compile` recibe la ley de una vuelta y clasifica cada lugar que la ley escribe:

- **Transitorio**: nadie lo lee de una vuelta a la siguiente (banderas que se reescriben,
  temporales). La última vuelta, que siempre se ejecuta de forma canónica, lo deja bien.
- **Afín**: su valor nuevo es función afín, módulo una potencia de dos, de lugares afines y de cosas
  que no cambian. Evoluciona por una matriz elevada al número de vueltas (cuadrados sucesivos). Las
  reglas de ancho de x86 salen del análisis: un registro escrito a 32 bits es afín solo en sus 32
  bits bajos y nadie puede leerlo más ancho.
- **Binario**: su valor nuevo es lineal sobre GF(2) (XOR, rotaciones, desplazamientos, máscaras).
  Evoluciona por una matriz de bits elevada igual. Es el dominio del demonio original.
- Cualquier otro: la ley no tiene resolución cerrada y el ciclo corre como antes.

La **salida** se resuelve sobre la comparación que el propio grafo contiene: igualdad (se resuelve
`m·paso ≡ distancia (mód 2^ancho)`, con envolvimiento exacto) o desigualdad con o sin signo sobre un
valor de paso fijo. Que el paso es fijo se demuestra sobre la matriz, no se muestrea.

`resolve` responde para un estado: cuántas vueltas y los lugares tras todas menos la última. Antes
de elevar nada estima su propio coste contra el de las vueltas que sustituye, según la ruta
(traducida o interpretada), y si no compensa lo dice y no hace nada.

### 1.4 En el despacho real

- Ruta traducida (`Cache::Entry::run_state_vector`): la ley se compila una vez al traducir el bloque
  y queda junto a él; resolver es de solo lectura, así que los trabajadores la usan a la vez.
- Ruta interpretada (`Cpu::try_state_vector_batch`): una pequeña caché por procesador, con los bytes
  del ciclo como llave; si el código cambia, la ley se compone de nuevo.
- Todas las leyes anteriores siguen delante, tal cual, y en su mismo orden. El compositor se
  consulta al final, para lo que ninguna cubre. `set_composer_first` invierte el orden; las pruebas
  lo usan para demostrar que el compositor encuentra por sí solo también lo que ellas cubren.
- Un procesador recién construido tiene el compositor apagado y se comporta como Laplace 10 camino
  por camino; lo enciende la sesión en el nivel 4. Así lo exigieron dos pruebas anteriores
  (`prime_ether_arm64` y `portable_interpreter_block`), que fijan qué ruta resuelve ciertos ciclos:
  con el compositor encendido por defecto y delante de la recurrencia binaria fallaban, y se corrigió
  el compositor, no las pruebas.
- El contrato de tiempo es el de Laplace 10: se retira el número exacto de instrucciones, la última
  vuelta se ejecuta, y nunca se pasa del presupuesto del tablero.

Interruptor: botón «Mundo X», nivel **4 · el compositor** (por defecto). En el nivel 3 la máquina es
Laplace 10 exacto.

## 2. Qué se mide y cómo (diagnóstico)

`mundo_x_state.composer`: `laws_composed`, `laws_reused`, `laws` (cuántas con resolución cerrada y
por qué las demás no: `incomplete`, `memory`, `no_domain`, `no_exit`…), `loops_resolved`,
`steps_not_executed`, `not_answered` (por qué una ley resoluble no respondió para un estado:
`few_rounds`, `not_worth`, `not_fixed_step`, `moving_bound`, `unreadable`) y
`resolved_by_infinitecore`. En `resolution.of_them` aparece `composed_laws` separado de
`counting_loops` (Laplace 10) y de `zero_regions`. Nada que hizo el JIT u otro operador se le apunta.

## 3. Pruebas

| Prueba | Qué demuestra |
|---|---|
| `reverse_windows_laplace_composer` | Sin procesador. Potencias afines y binarias contra recorrer; solucionadores contra contar; **20.000 composiciones de leyes aleatorias** (15.513 con memoria) iguales a aplicar una tras otra; el **demonio original**: sus 33 estados sin y con la intervención del tic 9, y 0xA142 → 0x9104 en un millón de generaciones; **InfiniteCore** resolviendo esa misma ley compuesta |
| `reverse_windows_law_composer` | Con el procesador. 24.000 bloques aleatorios generados, unos 19.000 que Éter decodifica enteros: la ley compuesta, evaluada, es lo que el procesador hace. Diez leyes que nadie programó (el ejemplo del mandato y variantes, cúbica, duplicación, `LEA`, pares de Fibonacci, dos leyes binarias) resueltas solo por el compositor, iguales a paso a paso sobre millones de instrucciones. Ciclos aleatorios con todo el repertorio. Escalabilidad. En ARM64, con el código traducido real |
| Todas las de Laplace 10 | Sin cambios: siguen pasando |

Medido en este servidor (x86-64):

- Demonio original, un millón de generaciones: recorriendo 12.141 µs; por el compositor 18,7 µs.
- Escalabilidad afín: 0,9 µs para mil vueltas, 1,5 µs para un millón, 2,2 µs para mil millones.
  Binaria (64 bits): 57 µs para un millón, 92 µs para mil millones; para mil vueltas se declina en
  0,17 µs porque no compensa. Crecimiento logarítmico en los dos dominios.
- **InfiniteCore**: resuelve exacto la ley compuesta del millón de generaciones (119 puertas, 16
  cúbits, 272 bytes de tablero) en 91 µs. El producto directo de la misma ley tarda 0,05 µs. Hoy
  InfiniteCore es correcto y unas 1.900 veces más caro para este dominio; por eso el despacho no lo
  elige y `resolved_by_infinitecore` es 0. No se ha encontrado todavía una transformación de Windows
  donde sea el camino más barato.

## 4. Alcance medido en ntoskrnl 19041

Con el compositor real (`experimentos/leyes/compositor.cpp`, local): de 21.269 saltos cortos hacia
atrás, 3.015 son ciclos de un bloque que Éter describe, y **los 3.015 quedan expresados enteros como
ley compuesta** (22 nodos de media).

| De esas 3.015 leyes | Lugares |
|---|---|
| Con resolución cerrada hoy (afín o binaria) | 212 (Laplace 10: 196) |
| **Leen o escriben memoria**: expresadas; les falta el mecanismo de regiones | **2.762** |
| Algún registro evoluciona fuera de los dominios cerrados | 30 |
| La salida no es una comparación de valores afines | 11 |

De las leyes de memoria, 1.095 escriben; en 332 el valor guardado viene directo de una lectura
(copias). Los otros 18.254 saltos no son un solo bloque de Éter: tienen instrucciones fuera de su
repertorio o varios bloques.

Es un conteo de lugares, no de tiempo. **Laplace 11 no promete un arranque más rápido**: lo que hoy
resuelve directo sigue siendo una fracción pequeña de las instrucciones de Windows. Lo que cambia es
que el 92 % de los ciclos descritos ya está escrito en la forma en que se puede resolver, y que el
siguiente mecanismo no necesita reconocedores.

## 5. Memoria: las leyes que leen y escriben

La memoria entra en la misma ley, no en un mecanismo aparte.

- Una **lectura en una dirección que no se mueve** vale lo mismo en todas las vueltas mientras
  ninguna escritura de la ley la alcance: es una cantidad más de la que la ley depende (cotas y
  sumandos en memoria, lo normal en código compilado).
- Una **escritura en una dirección que avanza con paso fijo**, de un valor que no cambia, es una
  **región rellena con un patrón**; de un valor que trajo una lectura de la misma vuelta, una
  **región copiada**. Varias escrituras que juntas cubren un periodo entero son una sola región.
- El plan (`plan.hpp`) enuncia esas regiones en direcciones del huésped (`Plan::Region`: Fill, Copy,
  Read) y exige que toda región escrita esté separada de cualquier otra y de todo byte que la ley
  lee: así el orden de las vueltas deja de importar. Si no se cumple, declina (`layout`).
- El dueño de la memoria responde por ella (`x86_memory_law.inc`): **admite** solo vueltas cuyos
  accesos caen en RAM ordinaria que el procesador puede tocar ahora mismo como lo haría la
  instrucción (presente, permitida, bits accedido/sucio ya puestos, sin dispositivo, sin tabla de
  páginas, sin celda coherente, sin los bytes del propio ciclo) y **colapsa** las regiones con las
  mismas llamadas de QRAM que usan las cadenas y los ceros por región (`fill`,
  `try_fill_repeating_page`, `copy_ram_block`): una página entera va como regla o página
  compartida, no como bytes. Antes de escribir comprueba otra vez la separación, ahora en
  direcciones físicas (dos direcciones pueden ser el mismo byte).
- La **última vuelta se ejecuta tal cual y está dentro de lo admitido**: es la que deja banderas y
  temporales, así que tiene que completarse. Una vuelta que vaya a fallar se entra por ejecución
  normal, con todo como lo dejó la anterior. (Este punto fue un fallo real, encontrado rompiendo el
  código a propósito: sin él, las banderas en el momento del fallo de página eran viejas.)
- **Un ciclo entero, no un bloque**: Éter corta sus bloques donde le conviene traducir (tras una
  multiplicación, ante un DEC que sigue a un acarreo, a las cuatro escrituras). `decode_loop` usa
  el mismo decodificador bloque tras bloque y la ley del ciclo es la composición de la tirada.
  Con eso también se resuelven ciclos de registros que Éter parte en dos.
- Despacho: `memory_law_candidate()` / `try_memory_law_batch()` se preguntan **después** de todo
  operador escrito para un ciclo concreto y **antes** del código traducido, en el turno que tiene
  el bus (tablero y `run_boot_batch`). Una tabla por cabeza de ciclo (2 entradas por conjunto) y un
  ritmo de examen (un ciclo nuevo cada 4.096 instrucciones) acotan el coste de mirar.

Qué **no** resuelve todavía y por qué se rechaza (se cuenta por causa en el diagnóstico):
`memory` (dirección no afín, o valor guardado que ni es fijo ni lo trajo una lectura: leer-operar-
escribir), `memory_carried` (un registro arrastrado depende de lo que hay en memoria: sumas de
comprobación), `memory_exit` (la salida depende de memoria: búsquedas), escrituras con huecos, copias
solapadas. En todos esos casos corre la ruta de siempre, sin tocar nada.

Medido en este servidor (x86-64, contra el intérprete; **no es el teléfono**): rellenar 1 MiB,
0,04 ms por ley frente a 75 ms paso a paso; copiar 1 MiB, 0,10 ms frente a 120 ms; copiar 256
páginas que QRAM guarda como regla: 0 páginas materializadas por la ley, 256 paso a paso.

Pruebas (`x86_memory_law_test.cpp`): 11 ciclos deducidos; intervenciones (página ausente por
arriba y por abajo, solo lectura, bits accedido/sucio, un marco con dos direcciones, solapes,
intercambio que no es copia, bytes del propio ciclo conservados y reescritos, turnos que cortan,
código cambiado, escrituras externas); 6.000 ciclos armados al azar, 1.500 de ellos por el despacho
real de la máquina; 0 diferencias en registros, banderas, RIP, instrucciones, fallo, CR2 y memoria
(tablas de páginas incluidas). 14 roturas deliberadas del código: las 13 que afectan al resultado se
detectan; la decimocuarta (quitar la separación en direcciones del huésped) la cubre la separación
física, que es redundante con ella a propósito.

## 6. Lo que falta, sin adornos

| Del mandato | Estado |
|---|---|
| Forma universal y compositor | Hecho y probado |
| Deducción automática (afín, binaria, salidas) | Hecho y probado |
| Memoria: rellenos y copias como regiones de QRAM, lecturas fijas | **Hecho y probado** (sección 5) |
| Memoria: leer-operar-escribir, sumas, búsquedas, huecos, copias solapadas | Expresadas; **no resueltas**; contadas por causa |
| InfiniteCore dentro del compositor | Demostrado exacto y medido; no elegido por coste (≈1.900 veces más caro aquí) |
| SIMD, punto flotante, criptografía, GPU, disco, dispositivos, tiempo | La forma los admite (`Space`, nodos opacos, efectos). No hay todavía productores de sus leyes: Éter solo decodifica el repertorio entero |
| Bridge X como índice de qué invalida cada ley | No. Cada resolución relee el universo; no hay leyes guardadas con resultado |
| Horizonte propio de Laplace entre las 16 vCPU | No: sigue siendo el presupuesto del tablero |
| Banderas bit a bit | Expresadas como opacas con dependencias exactas; las fija la última vuelta |
| Prueba 6 del mandato (universo compartido, 16 vCPU, con leyes de memoria) | No escrita |
| Alcance en ntoskrnl con las leyes de memoria | Sin volver a medir (la cifra de la sección 4 es anterior) |
| Arranque de Windows y velocidad en el teléfono | Sin validar aquí (no hay ISO) |
