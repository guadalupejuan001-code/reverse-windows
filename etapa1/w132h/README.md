# Prime 132.8 · Regresión del coordinador

El [punto de entrada](aplicar-pc.sh) reconstruye la 132.7 e incorpora la [corrección de la placa](prime.patch). El procesador usa la misma revisión de Mundo X, `c9d6669fe5dc9e3616902599d0a12a4d61f818a3`. La corrección de Prime tiene el árbol `a549993a323ef08ca1cccfb344f1418129165507`. La [lista de huellas](fuentes.sha256) incluye los archivos de Android, la sesión, la placa y el procesador.

## Cómo apareció

Al activar el bus adaptativo en la 132.7 se añadió una decisión interna a la selección de trabajadores de Android. La placa puede aplazar el grupo de trabajadores cuando detecta poco cálculo privado. El coordinador también puede tomar el bus por la política de la aplicación o porque las otras CPU cedieron su turno. Las tres situaciones comparten una ruta.

En la muestra de la ISO a los 690 segundos, la 132.6 había registrado 349,094 ampliaciones de llenado, mientras que la 132.7 registró 375. Los trabajadores pueden ampliar un llenado hasta 64 páginas. El coordinador calculaba su límite a partir de la cuota ordinaria, con lo que perdía esa oportunidad incluso si sobraba presupuesto. Cada página cuesta 352 pasos de este bucle. Los datos comparan dos arranques en máquinas distintas. La reproducción aislada verifica la diferencia de código.

## Qué cambia

Se reserva primero el turno de cada vCPU lista para ejecutar. Una vCPU secundaria que alcanza el llenado validado de memoria puede utilizar la parte libre del presupuesto del despacho. Se aplica el límite más estricto de las interrupciones, los temporizadores, los dispositivos y el tamaño máximo de la región. La parte adicional se descuenta una sola vez. Las instrucciones que siguen al llenado requieren otro turno.

Los nuevos campos `ether_next.zero_fill_coordinator_bursts` y `ether_next.zero_fill_coordinator_extra_steps` permiten auditar cuántas ampliaciones ocurrieron y cuántos pasos sobre la cuota ordinaria consumieron. Ambos se incluyen en los contadores de origen. Se excluyen de la suma directa para evitar duplicación.

### Una sola decisión de reparto

Durante el arranque de la 132.7, entre las capturas `c0067` y `c0076` (24,564 a 25,672 millones de pasos), la placa aplazó el grupo de trabajadores en 383,219 rondas. Hubo 25,007,608 pasos repartidos entre varios trabajadores. En la 132.6, entre `c0049` y `c0053` (24,582 a 25,612 millones), hubo 717,745,220. Son tramos de extensión parecida y distintas máquinas. Los tiempos por sí solos no prueban la causa.

El código sí muestra que, incluso cuando la aplicación seleccionaba el grupo de trabajadores, tras dos muestras con menos de un cuarto del trabajo privado la placa podía suplirlo durante 64 rondas. La sesión de Windows deja esa decisión a `VmBusPolicy` o al equivalente del banco. Mantiene la adaptación de anchura, la cesión por PAUSE, las restricciones térmicas del anfitrión y los límites por interrupciones. Se registran `laplace_circuit.session_selects_bus` y `cpu_topology.bus_backoff_rounds` para verificar la ruta.

## Reproducción del fallo

El [control del coordinador](coordinador.sh) usa el programa y las comprobaciones de `tests/zero_fill_burst_test.cpp` de Prime. El [instrumento](coordinador.py) fija 16 vCPU, mantiene ocupado otro procesador y fuerza la ruta del coordinador. Varía el presupuesto con la semilla 1328001, desde 1 hasta 131,072 pasos. Verifica cada límite y contrasta la memoria de 4,096 páginas, las páginas adyacentes, las banderas, los registros y los retiros del procesador de llenado con una ejecución escalar.

| Medida del llenado de 16 MiB | [132.7](evidencia/turnos-132-7.txt) | [132.8](evidencia/turnos-132-8-credito.txt) |
|---|---:|---:|
| Retiros de la vCPU de llenado | 1,441,952 | 1,441,952 |
| Ampliaciones del coordinador | 0 | 92 |
| Páginas por región, máximo | 2 | 64 |
| Páginas cubiertas por regiones | 2,230 | 4,065 |
| Tiempo en x86-64 | 71.62 ms | 9.45 ms |

La tabla aísla la primera corrección, antes de ajustar la decisión de reparto. El [registro de las dos correcciones juntas](evidencia/turnos-132-8.txt) conserva el control posterior. Una ejecución por versión. La duración del arranque debe medirse por separado. Para reproducir el control, desde esta carpeta, tras reconstruir cada versión, ejecuta `bash coordinador.sh "$RUTA_PRIME"`.

## Fuzzing diferencial en ARM64

El [generador de cadenas](../w132g/cadenas.cpp) mantiene los bloques activos al cambiar los operandos, el código y la RAM. Compara el estado después de cada turno. Si encuentra una diferencia, conserva la semilla y reduce el programa siempre que la divergencia se reproduzca al empezar de nuevo. Si dependía del historial, indica el lote que debe reproducirse.

La [campaña ARM64](https://github.com/guadalupejuan001-code/reverse-windows/actions/runs/49492193996) corresponde a la 132.7. El motor de CPU es el mismo que en la 132.8. La placa cambió y se evalúa por separado con el control de presupuesto y el arranque de la ISO.

| Corpus | Ejecución | Diferencias |
|---|---:|---:|
| [4,096 programas de cadenas, 96 repeticiones por programa](../w132g/evidencia/cadenas.txt) | 1,063,042 turnos | 0 |
| [10,000 programas sin encadenar memoria](../w132g/evidencia/maquina-off.txt) | 30,000 comparaciones | 0 |
| [10,000 programas con encadenamiento de memoria](../w132g/evidencia/maquina-on.txt) | 30,000 comparaciones | 0 |

Las semillas de cadenas empiezan en 1327000. Hubo 8,192 cambios de código, 16,384 cambios de datos y 1,908,620 pasos resueltos dentro de cadenas después de su primer bloque. Las dos series de programas generales usaron 132706 y 132707. Cada resultado se contrasta con la CPU escalar en tres modos de ejecución. Los registros de la [campaña](../w132g/evidencia/fuzz.json) permiten identificar la compilación. Para reproducirla en ARM64, ejecuta `bash ../w132g/fuzz.sh "$RUTA_PRIME" "$RUTA_SALIDA"`.
