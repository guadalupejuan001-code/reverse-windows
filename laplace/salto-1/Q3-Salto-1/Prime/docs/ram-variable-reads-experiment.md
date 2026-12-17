# QRAM: extensión experimental de las lecturas

## Decisión

Sí hay trabajo útil más allá de las lecturas de 32 bytes, pero la misma
reconstrucción no mejora todas las representaciones. Se entrega una extensión
para **reglas generadas con cambios**, en peticiones cortas de hasta 256 bytes,
incluidas las desalineadas. La opción nueva queda **desactivada por defecto**.

El caso más claro de la medición final fue `seeded_packed8`, 65 bytes:
90.58 a 70.54 ns/op, velocidad efectiva 684.33 a 878.71 MiB/s
(1.284×; aproximadamente 28.4% más throughput y 22.1% menos tiempo).
Las cinco muestras de cada variante tienen rangos separados en ese caso.
Otros tamaños presentan medianas favorables, pero mayor dispersión.
El control `zero_plain`, 256 bytes, empeoró: 16.91 a 20.52 ns/op.
Ese resultado impide presentar esta ampliación como mejora general de QRAM.

Con la opción apagada, el **binario completo del benchmark** es idéntico
byte por byte al compilado con la fuente anterior: SHA-256
`9504b224afe6d19110dd0d5bf598c45e7f7f2fa09b41866ed7b9e38bed957374`.
Esta comprobación describe ese ejecutable Linux y sus flags; no es una
comparación de APK ni una certificación de todos los compiladores.

## Base y alcance del código

- Base inmediata Mundo X: `f1ccd587cb639350352d32270300b8a1aaef039a`.
- Base inmediata Prime: `c8dee39eb51e0eb1ea259a8c74f2c1c31b2decab`.
- El experimento anterior ya tenía bus de 256 bits y lectura compacta rápida
  de 32 bytes. La nueva comparación es contra esa versión, no contra una
  implementación que carezca de la mejora anterior.
- Rama: `experiment/ram-bus-variable-reads`; los commits finales se registran
  en el manifiesto y los bundles del paquete.
- La referencia histórica MemoryFabric `9bda35773a1d634fcf1c29566da9093f62d6c70b`
  sigue documentada en la entrega previa; aquí se conserva el contrato de
  bloques variables de MemoryFabric.
- No se construyó una APK ni se modificó ESP.12.5. Tampoco se ejecutó un
  arranque de Windows o una sesión Android/ARM64 en este trabajo.

`MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1` habilita la especialización.
Su valor predeterminado es cero. En CMake se controla con
`REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON`; el valor se aplica de forma
uniforme al emulador y a la unidad privada de QuantumRam.

### Algoritmo

La ruta genérica anterior reconstruye todo el rango y después vuelve a
calcular las palabras modificadas para superponerlas. En una regla generada,
esa repetición vuelve a ejecutar la mezcla de coordenadas.

El helper nuevo recorre los cambios ordenados y escribe tramos disjuntos:
reconstruye la base únicamente entre palabras modificadas y emite cada palabra
modificada desde su coeficiente final. No crea una página temporal, una caché
ni memoria retenida nueva. Atiende exactamente los bytes solicitados.

Se conserva la ruta fija de 32 bytes alineada a palabra de ocho bytes y la
lectura que cabe en una sola palabra modificada. Los rangos mayores de
256 bytes, las reglas uniformes, los ceros sin cambios y la RAM densa
conservan sus algoritmos. **256 bytes** es el límite del helper experimental;
**256 bits** sigue siendo el ancho de transporte, equivalente a 32 bytes.
No son el mismo parámetro.

La configuración de CMake se entrega para una futura compilación integrada;
esta sesión compiló mediante los runners directos de g++, sin ejecutar CMake.

Las solicitudes que cruzan páginas siguen dividiéndose en el lector
existente. Los conectores, medios, prelectura de células cuánticas, ventanas
de dispositivos, escritura, undo, invalidación y propiedad de la RAM no se
trasladan al helper. La optimización no concede atomicidad x86 adicional.

## Qué mostraron los candidatos descartados

1. **v1: tramos para todos los tamaños.** Pasó integridad, pero dividir
   lecturas largas podía ser peor que una reconstrucción masiva con overlays.
2. **v2: limitar los tramos a 256 bytes.** El cuerpo para 4 KiB era el anterior,
   pero GCC dejó de insertar algunas operaciones dentro del bucle y añadió
   llamadas por palabra modificada. La misma fuente funcional no garantizó el
   mismo rendimiento compilado.
3. **v3: helper fuera de línea.** Recuperó el bucle masivo, pero cambiar el
   tamaño de las funciones alteró inlining en MemoryFabric. Su wrapper pasó
   de 849 a 2,206 bytes y de 104 a 200 bytes de pila en esos binarios; incluso
   las rutas densas, que no usaban el helper, podían pagar costes distintos.
   Además, algunas reglas uniformes empeoraron con la reconstrucción por tramos.
4. **v4: solo reglas generadas y opción explícita.** Conserva el experimento
   útil y permite comparar sin cambiar el perfil estable. Aún presenta un
   control desfavorable, por lo que no se activa globalmente.

El ensamblador demuestra los cambios de llamadas/inlining observados, pero no
se atribuyen todos los nanosegundos exclusivamente a ellos: disposición del
código, caché, predicción y variación del host también influyen.
Se conservan fuentes o parches exactos y resultados de los candidatos
descartados; sus hashes coinciden con las fuentes registradas al medir.

## Medición final v4

Se ejecutaron **870 procesos medidos**: 87 combinaciones × dos variantes ×
cinco repeticiones. Hubo 121,500,000 lecturas de throughput
y 1,781,760 muestras individuales de latencia.
El orden de los casos y de cada pareja base/candidato se aleatoriza con semilla
fija. Ambos binarios usan bus de 256 bits y las mismas peticiones.

Host: Linux x86-64, Intel Xeon Platinum 8573C, g++ 14.2.0, afinidad CPU
[0]. Flags principales: C++17, `-O3 -DNDEBUG
-frounding-math -pthread`, sin `-march=native`. No hubo compilaciones propias
durante las mediciones. Los registros guardan CPU, límites del contenedor,
flags completos, hashes, hora y orden de cada proceso.

La matriz incluye 14 tamaños de 1 a 4,096 bytes, siete representaciones y
casos desalineados. Cada fixture contiene 256 páginas activas y una adicional
para cruces. Las reglas generadas usan prefijo cero de tamaño cero; sus
páginas permanecen compactas. El oráculo comprueba todos los bytes de cada
rango posible antes de cronometrar y los checksums coinciden entre variantes.

### Throughput y tiempo por petición

Los valores son medianas de cinco procesos. El cociente es tiempo de la base
dividido por tiempo del experimento; más de 1 significa mayor velocidad.
Los rangos son mínimo/máximo observados, **no intervalos de confianza**.

| Representación | Bytes | Inicio | Base ns/op | Experimento ns/op | Velocidad relativa | Rangos solapados |
|---|---:|---:|---:|---:|---:|---|
| `seeded_packed8` | 16 | 0 | 43.81 | 39.88 | 1.099× | Sí |
| `seeded_packed8` | 32 | 0 | 36.21 | 36.10 | 1.003× | Sí |
| `seeded_packed8` | 32 | 7 | 63.95 | 54.24 | 1.179× | Sí |
| `seeded_packed8` | 64 | 0 | 93.80 | 65.21 | 1.438× | Sí |
| `seeded_packed8` | 65 | 0 | 90.58 | 70.54 | 1.284× | No |
| `seeded_packed8` | 128 | 0 | 114.26 | 100.43 | 1.138× | Sí |
| `seeded_packed8` | 256 | 0 | 177.44 | 150.70 | 1.177× | Sí |
| `seeded_packed8` | 4096 | 0 | 1,951.56 | 2,120.06 | 0.921× | Sí |
| `zero_spread16` | 64 | 0 | 27.77 | 28.70 | 0.967× | Sí |
| `zero_packed8` | 256 | 0 | 54.35 | 59.37 | 0.915× | Sí |
| `zero_plain` | 256 | 0 | 16.91 | 20.52 | 0.824× | No |
| `dense` | 16 | 0 | 15.10 | 16.65 | 0.907× | Sí |
| `dense` | 4096 | 0 | 60.60 | 74.25 | 0.816× | Sí |

En la matriz final, un caso tiene rangos separados a favor del experimento,
uno en contra y 85 tienen solapamiento. Esto no demuestra ausencia de efectos
en los demás casos; limita la fuerza de las conclusiones de esta corrida.
Los datos completos incluyen mínimos, máximos, medianas y desviación absoluta
mediana por escenario. No se extrapolan las mejoras parciales a todo Windows.

### Latencia y velocidad efectiva

| Caso | Variante | MiB/s | p50 ns | p95 ns | p99 ns |
|---|---|---:|---:|---:|---:|
| seeded_packed8, 65 B | baseline | 684.33 | 107 | 109 | 112 |
| seeded_packed8, 65 B | candidate | 878.71 | 85 | 87 | 90 |
| seeded_packed8, 128 B | baseline | 1,068.34 | 129 | 133 | 136 |
| seeded_packed8, 128 B | candidate | 1,215.47 | 109 | 113 | 192 |
| seeded_packed8, 256 B | baseline | 1,375.88 | 180 | 184 | 186 |
| seeded_packed8, 256 B | candidate | 1,620.02 | 160 | 163 | 167 |
| zero_plain, 256 B | baseline | 14,439.07 | 35 | 36 | 41 |
| zero_plain, 256 B | candidate | 11,895.41 | 35 | 37 | 53 |

Las latencias proceden de 2,048 lecturas dependientes por proceso,
cronometradas individualmente. Incluyen el coste de lectura del reloj, cuya
mediana fue aproximadamente 22 ns; no se ha restado. El tiempo por petición
de la tabla anterior procede del lote sin reloj por operación y no debe
confundirse con estos percentiles. El p99 no mejora en todos los casos.

### Memoria y ausencia de respaldo

| Representación | Payload QRAM (bytes) | Metadatos (bytes) |
|---|---:|---:|
| `zero_plain` | 0 | 14,376 |
| `seeded_plain` | 0 | 18,472 |
| `zero_packed8` | 22,616 | 49,328 |
| `seeded_packed8` | 22,616 | 53,424 |
| `zero_spread16` | 43,176 | 49,328 |
| `seeded_spread16` | 43,176 | 53,424 |
| `dense` | 1,052,672 | 49,328 |

Payload y metadatos son iguales entre variantes y permanecen iguales antes y
después de leer en las 870 mediciones. El espacio lógico es de
68,719,476,736 bytes (64 GiB), con presupuesto de payload de 4 MiB en este
benchmark. Los fixtures compactos tienen cero páginas densas. Se comprobaron
cero lecturas/escrituras de backing y cero páginas enviadas a respaldo.

El RSS se registra por separado: incluye proceso, oráculo de aproximadamente
1 MiB, buffers e instrumentos. No representa exclusivamente el contenido
residente de QRAM. El máximo RSS también incluye la historia del proceso.

Este trabajo no vuelve a medir la contención entre escritores. No cambia
sus locks ni el protocolo de propiedad; la prueba anterior de contención
permanece como evidencia histórica, no como una medición nueva del helper.

## Pruebas finales

La suite nueva ejecuta **237,038 comprobaciones y 49,100 lecturas por variante**:
candidato activado en 64/128/256 bits, perfil estable desactivado en 256 bits,
base anterior en 256 bits y candidato bajo ASan+UBSan.

Comprueba 35 tamaños de 0 a 8,193 bytes, ocho alineaciones, cruces de páginas,
extremo de los 64 GiB, cambios parciales/completos, límites de rango, reglas
con semilla, ceros, byte repetido y patrón repetido no uniforme. Usa un oráculo
de bytes independiente, guardas y páginas protegidas. No se produjeron
asignaciones ordinarias a `new` durante las lecturas ni variaciones de memoria
retenida. El contador no intercepta `new` alineado; ese límite está explícito.

También pasaron las seis regresiones existentes con el experimento activado,
ASan+UBSan y TSan del test anterior. Los gates de fuentes antes/después pasan
en las corridas finales. Una corrida exploratoria anterior conserva su fallo
global de procedencia porque cambió un comentario mientras se ejecutaba;
las pruebas individuales habían pasado y la corrida final se repitió sobre
fuentes congeladas. No se borró ni reinterpretó el fallo inicial.

La integración real de QuantumRamAuthority y EtherStateRam pasó con el flag
activado (208 comprobaciones en la segunda suite), y el chequeo sintáctico
del AndroidBootSession pasó en el host. Los tests con nombre ARM64 solo
ejecutan su fallback x86-64 aquí. No validan NEON ni un APK Android.

LeakSanitizer se desactivó explícitamente por la incompatibilidad del entorno
con su inspección bajo ptrace. ASan y UBSan sí se ejecutaron; no se afirma una
verificación de fugas de memoria.

## Reproducción y evidencias

El paquete contiene los cinco repositorios en bundles y una restauración sin
red que verifica hashes, commits y el lock de dependencias. El README de
`experiments/ram_bus_reads` incluye los comandos completos para extraer la
base, ejecutar integridad, regresiones, integración y rendimiento.

- `evidencia/bench-v4/`: datos finales, resumen, comparaciones, comandos,
  manifest de binarios y gate de fuentes.
- `evidencia/build-v4/stable_binary_comparison.json`: igualdad del binario
  estable con la base de este experimento.
- `evidencia/final-tests/`, `final-regressions/`, `final-integration/`:
  resultados definitivos de integridad y compatibilidad.
- `evidencia/bench/` y `exploracion/`: candidatos previos, fuentes exactas y
  evidencia de las regresiones detectadas.
- `parches/`: revisión de cambios respecto de f1ccd587/Prime c8dee39.

Los commits son locales y se entregan en los bundles. La decisión pendiente
para una integración general es conseguir beneficios sin regresiones en los
controles y medir el comportamiento del compilador y del dispositivo ARM64.
