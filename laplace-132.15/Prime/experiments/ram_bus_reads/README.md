# QRAM: lecturas de tamaño variable

Extensión experimental del bus RAM de 256 bits y la lectura compacta de 32 bytes.
Compara el nuevo lector con Mundo X
`f1ccd587cb639350352d32270300b8a1aaef039a`, que ya incluye la primera optimización.
No es una APK ni incorpora cambios en ESP.12.5. La nueva especialización está
**desactivada por defecto**; los runners comparativos la habilitan explícitamente.

## Qué cambia

Con `MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1`, `EtherStateRam::copy_rule` puede
reconstruir las lecturas cortas de reglas generadas, de hasta 256 bytes dentro
de una página, recorriendo tramos disjuntos: genera la base
entre las palabras modificadas y emite cada palabra modificada directamente.
Así evita reconstruir la base de una palabra que inmediatamente iba a sustituir.

Se conservan la ruta fija de 32 bytes alineada a palabra de 8 bytes y la lectura
que cabe en una sola palabra modificada. Los bloques mayores de 256 bytes
mantienen el lector masivo anterior. El límite de 256 **bytes** de esta
estrategia es independiente del ancho de transporte de 256 **bits** (32 bytes).
La división por páginas continúa siendo responsabilidad del lector existente.

Las reglas uniformes con cambios conservan la reconstrucción anterior. Los
accesos escalares, reglas sin cambios, RAM densa, conectores, referencias a
medios, autoridad cuántica y ventanas de dispositivos conservan sus rutas.
No se añaden cachés, asignaciones dinámicas, escrituras de respaldo ni garantías
de atomicidad x86 nuevas. La sincronización y el propietario de la RAM siguen
siendo los mismos que antes del experimento.

La opción está apagada porque las primeras ampliaciones también alteraron las
decisiones de inlining del compilador y ralentizaron controles ajenos al algoritmo.
Con el valor cero se excluyen de compilación tanto el helper nuevo como su
despacho. La configuración de CMake `REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS`
(OFF/ON) aplica el mismo valor a todas las unidades, incluida QuantumRam.

## Requisitos

Linux x86-64, Python 3, Git, compilador C++17, pthreads y zlib. Las pruebas
protegidas por páginas usan `mmap`/`mprotect` cuando están disponibles. CMake
no es necesario. Las mediciones entregadas usan g++ 14.2.0 sin `-march=native`.

## Preparar la fuente anterior

Desde la raíz de Prime restaurada, el historial incluido permite extraer la base:

```bash
mkdir ../mundo-x-read-base
git -C deps/mundo-X archive f1ccd587cb639350352d32270300b8a1aaef039a \
  pc-android/native native/include native/src | tar -x -C ../mundo-x-read-base
```

## Integridad de lecturas

```bash
python3 experiments/ram_bus_reads/run_tests.py \
  --baseline-root ../mundo-x-read-base \
  --build-dir ../build-read-tests --out ../read-tests \
  --jobs 2 --sanitizers --disable-leak-detection
```

El runner prueba el candidato activado a 64/128/256 bits, la configuración
estable desactivada a 256 bits y, si se proporciona, la base a 256 bits. La suite
compara bytes, guardas, rangos, alineaciones, cruces de página y los últimos
bytes del espacio lógico de 64 GiB. También comprueba que leer no cambia el
payload ni los metadatos y no produce llamadas ordinarias a `new`.
El contador no intercepta `new` alineado; la comprobación de memoria retenida
es independiente de ese contador.

`--disable-leak-detection` desactiva **solo LeakSanitizer** de forma explícita,
porque el entorno de ejecución usado no permite su inspección bajo `ptrace`.
ASan y UBSan permanecen activos. Omita esa opción para habilitar detección de
fugas en un entorno que la admita. El runner no omite fallos automáticamente.

Las regresiones del experimento anterior y la integración real de Éter pueden
repetirse con sus propios runners, en directorios de salida nuevos:

```bash
python3 experiments/ram_bus256/run_regressions.py --read-spans-experimental \
  --build-dir ../build-read-regressions --out ../read-regressions
bash experiments/ram_bus256/verify_integration.sh ../build-ether-read ../ether-read-results g++ 1
```

## Comparación de rendimiento

Ejecutar cuando las compilaciones y otras pruebas hayan terminado:

```bash
python3 experiments/ram_bus_reads/run_reads.py \
  --baseline-root ../mundo-x-read-base \
  --build-dir ../build-read-benchmark --out ../read-benchmark \
  --profile core --repetitions 5
```

Para repetir también la comparación de binarios del perfil estable:

```bash
python3 experiments/ram_bus_reads/run_reads.py \
  --baseline-root ../mundo-x-read-base \
  --build-dir ../build-read-proof --out ../read-build-proof \
  --variants baseline,stable,candidate --build-only
```

`stable_binary_comparison.json` compara la fuente actual con macro cero contra
la base anterior. En el entorno medido, sus binarios completos fueron idénticos.
`candidate` siempre compila la macro a uno; `stable` y `baseline`, a cero.

La matriz `core` contiene 87 combinaciones por variante y repetición: tamaños
de 1, 2, 4, 8, 16, 17, 32, 33, 64, 65, 128, 129, 256 y 4096 bytes; siete
representaciones, con barridos adicionales de inicio desalineado. Cada caso
se ejecuta en un proceso separado. Ambas variantes usan el mismo bus de
256 bits, la misma petición y el mismo contenido esperado. El campo generado
usa un prefijo de ceros de tamaño cero; las páginas compactas deben permanecer
compactas. Una página adicional permite comprobar accesos que cruzan páginas.

- Throughput: tiempo de lote, bytes reales solicitados y checksum consumido.
- Latencia: 2048 lecturas dependientes con marcas de tiempo individuales;
  p50/p95/p99 sin restar el coste del reloj, que se reporta por separado.
- Memoria: payload y metadatos antes/después; RSS del proceso por separado.
  El RSS también incluye el oráculo y los instrumentos del benchmark.
- Integridad: todos los bytes de cada rango posible se verifican antes de
  medir; los checksums deben coincidir entre variantes y repeticiones.
- Procedencia: hashes de fuentes, compilador, binarios y comandos, y rechazo
  de binarios desactualizados cuando se usa `--skip-build`.

Los datos brutos y sus resúmenes son JSON/JSONL. Las diferencias menores o los
intervalos solapados necesitan una interpretación prudente: estas mediciones
son de lecturas sintéticas de QRAM en Linux, no del arranque completo de Windows
ni del rendimiento ARM64/NEON de un Galaxy.

La extensión no vuelve a medir la contención entre escritores: no modifica el
protocolo de propiedad, locks o escrituras. Los resultados de contención del
experimento de bus original no deben atribuirse como una nueva medición aquí.
