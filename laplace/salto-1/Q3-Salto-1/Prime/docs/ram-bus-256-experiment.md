# Bus RAM virtual de 256 bits: experimento sobre QRAM ESP.12.3

## Resultado y alcance

Se desarrolló y verificó una extensión experimental de la QRAM reciente: anchos de transporte seleccionables de 64, 128 y 256 bits, ruta fija de 32 bytes y reconstrucción de reglas compactas de 32 bytes en una pasada. El valor por defecto sigue siendo 256 bits. La mejora clara frente a la ruta de 256 bits anterior fue la lectura de reglas compactas: **302.29 → 408.65 MiB/s, +35.19%**, mediana de cinco ejecuciones.

El ancho de 256 bits no resulta universalmente más rápido que 64 o 128 en este servidor. Con una petición idéntica de 32 bytes, los rendimientos de memoria densa son próximos y sus rangos se superponen. Reducir el número de llamadas aporta una mejora distinta: una llamada de 32 bytes evita repetir comprobaciones y consultas a la autoridad. Los resultados de ambas comparaciones se publican por separado.

Se completaron **640 mediciones verificadas**, 474.000.000 operaciones lógicas temporizadas y cinco repeticiones por combinación. No hubo diferencias de checksum entre anchos para la misma carga, ni lecturas, escrituras o páginas de respaldo. Estos resultados proceden de Linux x86-64 y no miden un arranque de Windows ni un Galaxy.

## Fuentes comprobadas antes de modificar

- Paquete reciente: `REVERSE-Windows-ESP123-QRAM.zip`.
- Prime base: `f9509db8cd3735da64869551272f2470db75b2c0`.
- Mundo X base: `35cc0889262f4fdba9609fe731c2a4e0ae07c340`.
- Referencia solicitada: [MemoryFabric, revisión 9bda35773a1d634fcf1c29566da9093f62d6c70b](https://github.com/guadalupejuan001-code/mundo-X/blob/9bda35773a1d634fcf1c29566da9093f62d6c70b/pc-android/native/memory_fabric.hpp).
- SHA Git del blob histórico `memory_fabric.hpp`: `b8d1066a2145de860621137bc3aeab66c1174495`.
- SHA Git del blob histórico `ether_state_ram.hpp`: `a298271930ad56489bf2f3e190550bb35f22d341`.

La revisión histórica acepta bloques de tamaño variable. La QRAM reciente ya tenía `ram_bus.hpp` de 32 bytes, escrituras compactas de hasta 64 bytes, reglas, base de Éter y referencias a ISO. Se conservó esa base reciente. Su prueba original de QRAM pasó 7.413 comprobaciones antes de desarrollar los cambios.

Se conservaron también la recuperación limitada de `WAITING_RAM`, el intervalo adaptativo de compactación reciente y el perfil Android que pasa un directorio de respaldo vacío. La API legacy para adjuntar respaldo sigue existiendo; el perfil probado no la utiliza.

## Cambios

1. `deps/mundo-X/pc-android/native/ram_bus.hpp`: selección de `MUNDO_X_RAM_BUS_BITS=64|128|256`, validación en compilación, helpers de tamaño fijo y transferencia común de 32 bytes sin bucle dinámico. Todas las partes de un bloque de 32 se capturan antes de almacenar para conservar el comportamiento de `memmove` ante solapamiento. El umbral de delegación al copiador de bloques grandes permanece en 128 bytes para los tres anchos.
2. `ether_state_ram.hpp`: una lectura alineada de 32 bytes de una regla con parches reconstruye cuatro palabras en una sola pasada. Evita generar la base y luego volver a generar las palabras modificadas. Usa un operando transitorio de 32 bytes en la pila, sin nueva caché persistente, páginas densas adicionales ni respaldo.
3. `cmake/RamBus.cmake`, CMake principal y CMake Android: la opción `REVERSE_WINDOWS_RAM_BUS_BITS` se propaga a todas las unidades de traducción, incluida la biblioteca de autoridad cuántica. Así se evita mezclar definiciones de distinto ancho dentro de un ejecutable. Por defecto: 256.
4. Pruebas existentes que asumían siempre 256 bits pasan a comprobar el ancho configurado. El diagnóstico existente continúa mostrando `ram_bus_width_bits` y `ram_bus_transfer_bytes`.
5. `experiments/ram_bus256/`: prueba independiente con oráculo de bytes, benchmark sobre MemoryFabric real, ejecutores reproducibles y CMake opcional.

Las instrucciones x86, el planificador, las rutas LOCK, las ventanas de dispositivos y las reglas de asignación no se sustituyeron por implementaciones nuevas.

## Comparación A: la misma petición de 32 bytes

Medianas de cinco ejecuciones, MiB/s efectivos; 1 MiB = 1.048.576 bytes. Una lectura o escritura cuenta 32 bytes útiles; escritura+lectura cuenta 64. Son bytes de la API del huésped, no tráfico físico de DRAM. Las peticiones grandes, sus comprobaciones y la autoridad son iguales entre variantes.

| Escenario | 64 bits | 128 bits | 256 bits nuevo | 256 bits anterior |
|---|---:|---:|---:|---:|
| Lectura densa secuencial | 2327.75 | 2367.91 | 2271.46 | 2268.88 |
| Escritura densa secuencial | 1560.60 | 1782.81 | 1845.47 | 1731.98 |
| Escritura + lectura densa | 2023.82 | 2187.53 | 2324.04 | 2027.57 |
| Lectura seudoaleatoria LCG | 1420.50 | 1364.85 | 1451.81 | 1352.31 |
| Lectura de reglas compactas | 423.72 | 405.40 | 408.65 | 302.29 |
| Escritura compacta desalineada | 212.32 | 209.24 | 219.51 | 224.65 |
| Lectura densa con base de Éter | 2105.30 | 2263.05 | 1997.50 | 1836.70 |

La ganancia de lectura compacta es una mejora de reconstrucción compartida por los tres anchos. No debe atribuirse toda al número 256. En la comparación nuevo256/anterior256, los cinco resultados de lectura compacta ocuparon rangos de **359.56–429.06** y **283.36–329.13 MiB/s**, respectivamente. Para lectura densa, el rango nuevo256 fue **2046.83–2517.10 MiB/s** y el anterior **2251.96–2373.51 MiB/s**: no se sostiene una mejora universal de lectura densa.

## Comparación B: cantidad de llamadas

El trabajo lógico sigue siendo 32 bytes. En 64 bits se hacen cuatro llamadas de 8; en 128 bits, dos de 16; en 256 bits, una de 32. Esta tabla incluye el ahorro de consultas y comprobaciones de la API, además del transporte. Mantiene un solo bloqueo externo por operación lógica cuando corresponde.

| Escenario | 64 bits | 128 bits | 256 bits nuevo | 256 bits anterior |
|---|---:|---:|---:|---:|
| Lectura densa secuencial | 626.29 | 1315.33 | 2265.85 | 2164.49 |
| Escritura densa secuencial | 447.99 | 968.22 | 1825.47 | 1773.53 |
| Escritura + lectura densa | 502.94 | 1048.06 | 2201.33 | 2043.84 |
| Lectura seudoaleatoria LCG | 471.01 | 899.67 | 1299.04 | 1313.90 |
| Lectura de reglas compactas | 221.22 | 264.05 | 391.29 | 314.68 |
| Escritura compacta desalineada | 123.74 | 173.00 | 225.07 | 215.88 |
| Lectura densa con base de Éter | 576.25 | 1124.73 | 2050.93 | 1968.77 |

En lectura densa, la petición32 obtuvo **3.62×** frente a cuatro peticiones8, y **1.72×** frente a dos peticiones16. Esto no significa que todo Windows vaya a acelerarse esas veces. La implementación conserva los límites de cada acceso/instrucción huésped: no agrupa instrucciones independientes ni amplía accesos MMIO.

## Latencia

Cadena de punteros dependiente, permutación determinista, conjunto de trabajo de 4 MiB y 100.000 solicitudes por ejecución. La tabla muestra la mediana de los percentiles calculados en cada una de cinco ejecuciones; no un percentil combinado de todas ellas. Cada solicitud lleva dos lecturas de `steady_clock`. Se publican percentiles brutos, sin restar el coste del reloj.

| Ancho | p50, ns | p95, ns | p99, ns | Reloj, p50 ns |
|---|---:|---:|---:|---:|
| 64 | 72 | 97 | 118 | 21 |
| 128 | 71 | 92 | 120 | 21 |
| 256 | 71 | 93 | 118 | 22 |

El `ns_per_operation` de las cargas paralelas es tiempo amortizado del rendimiento agregado; no es latencia individual. Un campo de percentil cero con `latency_samples=0` significa que no se midió ese percentil.

## Hilos y contención

Lectores paralelos sobre RAM estable, misma petición32, rendimiento agregado:

| Hilos | 64 bits, MiB/s | 128 bits, MiB/s | 256 bits, MiB/s |
|---|---:|---:|---:|
| 1 | 2010.85 | 1663.12 | 1930.70 |
| 2 | 2255.31 | 2405.88 | 2417.21 |
| 4 | 4606.11 | 4418.39 | 4509.65 |
| 8 | 8674.36 | 9023.37 | 9038.66 |

El escenario de contención hace lectura32, incremento de una palabra de 64 bits y escritura32 sobre un único contador protegido por un mutex externo. Mide un caso sintético de fuerte disputa, no una corrida del instalador ni la telemetría C06. Cuenta 64 bytes por operación.

| Ancho, 8 hilos | MiB/s | try_lock fallidos | Espera tras fallo, media µs | Latencia operación p95, µs |
|---|---:|---:|---:|---:|
| 64 | 151.91 | 33.19% | 5.194 | 17.199 |
| 128 | 158.55 | 37.81% | 4.720 | 17.033 |
| 256 | 165.98 | 37.44% | 4.556 | 16.314 |

En 256 bits, ese escenario pasa de **466.33 MiB/s con un hilo** a **165.98 con ocho**: más escritores no eliminan la serialización de una misma ubicación. `lock_acquire_*` incluye todo el intento de adquisición; `blocked_wait_*` mide únicamente el intervalo de la llamada bloqueante tras fallar `try_lock`. Ambos son tiempos instrumentados, no un contador de tiempo dormido del sistema operativo. La prueba usa tres lecturas de reloj si la adquisición es inmediata y cuatro si falla `try_lock`.

## Memoria y 64 GiB lógicos

Capacidad lógica en todas las ejecuciones: **68.719.476.736 bytes = 64 GiB**, la constante actual de Prime. No se materializan 64 GiB físicos para realizar el experimento.

| Carga, misma petición32 | Contenido residente | Metadatos QRAM | RSS proceso, 256 bits, mediana |
|---|---:|---:|---:|
| Densa, 4 MiB | 4.194.304 bytes | 153.640 bytes | 6.500.352 bytes |
| Lectura compacta, 2.048 páginas | 98.304 bytes | 292.904 bytes | 2.461.696 bytes |
| Escritura compacta desalineada, 2.048 páginas | 118.784 bytes | 292.904 bytes | 2.498.560 bytes |
| Densa con base de Éter | 4.194.304 bytes | 157.736 bytes | 6.504.448 bytes |

El contenido y los metadatos fueron idénticos en los tres anchos para estas cargas `same_api`. Las 2.048 páginas compactas abarcan 8 MiB de direcciones, con 32 bytes modificados por página; el caso de lectura retiene 48 bytes de contenido por página, más metadatos. El ancho del transporte no cambia esa representación.

RSS incluye proceso, fixture, bibliotecas y buffers de medición. El pico obtenido por `getrusage` incluye la vida del proceso y su arranque; no se atribuye al bus. Para comparar almacenamiento QRAM deben usarse contenido residente y metadatos. Todos los escenarios usan una autoridad con presupuesto de 64 MiB y `has_page_backing=false`; `backing_reads`, `backing_writes` y `spilled_pages` son cero en las 640 filas.

## Coherencia preservada

Las escrituras continúan pasando por `MemoryFabric::note_write`, los preflights de la autoridad y la captura de undo. Permanecen las invalidaciones de código traducido, épocas de tablas de páginas y rangos observados. Los límites de página, de capacidad y de dispositivo siguen comprobándose antes de acceder. La prueba comprueba que un fallo de presupuesto o de autoridad no confirma parcialmente un operando.

La placa conserva la exclusión sobre RAM compartida, y las vistas privadas de Éter conservan su validación antes de retirar resultados. Las pruebas de escritores adquieren esa misma clase de exclusión externa; no inventan soporte multiwriter en un objeto que no lo promete. Lectores simultáneos requieren RAM estable.

Un transporte32 no promete una instrucción x86 atómica de 256 bits ni añade AVX. ARM64 representa el bloque mediante dos vectores NEON de 128 bits. Las operaciones LOCK/XCHG/CMPXCHG16B mantienen sus mecanismos existentes. Véase [Intel SDM, volumen 3A, operaciones atómicas y orden de memoria](https://cdrdv2-public.intel.com/835754/253668-sdm-vol-3a.pdf). Las regresiones sustentan ausencia de cambios observados en estos casos; no son una prueba exhaustiva de todo TSO.

## Validación

- Prueba nueva: **47.900 verificaciones por ancho**, 64/128/256, también en build Release.
- Oráculo byte a byte, solapamientos, colas, desalineación, guardas `PROT_NONE`, matriz de reglas32, campo con semilla, cruce de 4 KiB, último bloque de 64 GiB, rangos inválidos, undo, presupuesto, ventanas MMIO, autoridad y lectores/escritores coordinados.
- Regresiones: `ether_state_ram_test` (7.413), `pc_memory_fabric_test` (106), `x86_lock_rmw_test`, `x86_windows10_c09r_cpu_readiness_test` (154), `x86_ether_arm64_test` en fallback x86 y `pc_memory_test` (105). También pasó `pc_memory_fabric_test` de la base anterior.
- Proveedor Éter real: `quantum_ram_authority_test` PASS; `ether_state_ram_integration_test` PASS, 208 comprobaciones. Preparación de compatibilidad privada con hashes verificados, sin sustituir el proveedor. Sintaxis host de `AndroidBootSession` con QRAM packed y referencias ISO: PASS; no es ejecución Android.
- ASan + UBSan: PASS con LeakSanitizer desactivado explícitamente. ThreadSanitizer: PASS. LeakSanitizer no pudo verificarse porque el entorno usa `ptrace`; se conserva su mensaje y código de fallo original.
- Arquitectura de rendimiento: Intel Xeon Platinum 8573C, Linux x86-64, g++ 14.2.0, C++17, `-O3 -DNDEBUG -frounding-math -pthread`, sin `-march=native` ni AVX forzado.
- Orden aleatorio reproducible, cinco repeticiones, afinidad del proceso a los primeros N CPU permitidos. No hubo compilaciones propias simultáneas durante los benchmarks. El servidor sigue siendo un entorno compartido y la variación se publica.

## Evidencia y reproducción

El paquete contiene `evidencia/bench/raw.jsonl` (640 filas), `summary.json` (128 grupos), comandos, versión de compilador, afinidad y SHA256 de fuentes y ejecutables. También incluye logs de regresión, sanitizadores, auditoría y fuentes históricas verificadas. El benchmark nunca usa tiempos virtuales del huésped ni su frecuencia declarada para calcular MiB/s.

Desde las fuentes restauradas, consultar `experiments/ram_bus256/README.md`. El runner principal requiere Python 3, compilador C++17, pthreads y zlib. Puede compilar directamente con g++; CMake es opcional. La integración CMake se entrega, pero en este entorno el programa CMake no estaba instalado: las compilaciones ejecutadas fueron directas.

Quedan fuera de esta validación: ejecución NEON nativa en Android/ARM64, consumo o temperaturas del Galaxy, APK nueva, instalación completa de Windows y ganancia global de pasos por segundo. La entrega está marcada experimental y conserva los resultados modestos y los desfavorables junto con los favorables.
