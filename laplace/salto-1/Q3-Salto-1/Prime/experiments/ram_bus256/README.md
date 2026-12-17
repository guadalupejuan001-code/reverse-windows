# Experimento reproducible del bus RAM virtual de 256 bits

Este directorio prueba la autoridad real `MemoryFabric`/`EtherStateRam` de la
QRAM reciente. El informe completo está en
[`../../docs/ram-bus-256-experiment.md`](../../docs/ram-bus-256-experiment.md).

## Requisitos

Linux o entorno equivalente con Python 3, compilador C++17, pthreads y zlib
de desarrollo. La ejecución registrada usó g++ 14.2.0. CMake no es necesario
para el runner predeterminado. No se necesita la ISO de Windows, QSSD ni red.

## Comparación de los tres anchos

Desde la raíz de Prime:

```bash
python3 experiments/ram_bus256/run_experiments.py
```

Compila tres pruebas y tres benchmarks, ejecuta las pruebas y mide los anchos
64/128/256. Los directorios predeterminados `build` y `results` quedan dentro
de este directorio. El runner rechaza sobrescribir `raw.jsonl`; para repetir
conservar la evidencia anterior y usar `--out results-segunda-corrida`.

Los valores predeterminados son cinco repeticiones, 500.000 operaciones por
hilo para throughput, 100.000 para latencia y 50.000 por hilo para contención.
Con un hilo se ejecutan diez escenarios; con 2/4/8, lectores paralelos y RMW
con mutex. Cada escenario, modo y número de hilos tiene su propio proceso.

## Reproducir también la comparación con la QRAM anterior

El paquete de entrega contiene bundles de las fuentes completas y un script
de restauración. Desde el directorio descomprimido:

```bash
bash fuentes/restaurar-fuentes.sh ./Prime-bus256
mkdir Mundo-X-base
git -C Prime-bus256/deps/mundo-X archive \
  35cc0889262f4fdba9609fe731c2a4e0ae07c340 \
  pc-android/native native/include native/src | tar -x -C Mundo-X-base
python3 Prime-bus256/experiments/ram_bus256/run_experiments.py \
  --baseline-root Mundo-X-base \
  --build-dir build-bus256 \
  --out medidas-bus256 \
  --repetitions 5 --iterations 500000 \
  --contention-iterations 50000 --latency-iterations 100000 \
  --threads 1,2,4,8 --jobs 2
```

Esta configuración produce **640 filas verificadas**. La base original ya
tenía bus de 256 bits; la comparación `baseline256` mide los cambios nuevos
frente a esa implementación. Las fuentes históricas `9bda357...` se usan
como referencia de arquitectura, no como sustituto de QRAM ESP.12.3.

## Qué compara cada modo

| Modo | Petición lógica | Llamadas a MemoryFabric |
|---|---|---|
| `same_api` | 32 bytes | Una llamada32 en los tres anchos |
| `api_granularity` | 32 bytes | Cuatro llamadas8, dos llamadas16 o una llamada32 |

El segundo modo mide también la amortización de la API. No debe presentarse
como una ganancia exclusiva del ancho ni usarse para agrupar instrucciones
x86 independientes. En todos los casos se comprueban capacidad de 64 GiB,
checksum, ancho efectivo y ausencia de respaldo de RAM.

Para ejecutar un caso puntual después de compilar:

```bash
build-bus256/ram_bus_bench_256 --scenario compact_read \
  --mode same_api --iterations 500000 --threads 1
```

La ruta del binario depende de `--build-dir`. `--help` publica todos los
escenarios. `--compiler` permite seleccionar otro compilador que produzca
ejecutables para el entorno donde se está ejecutando el runner.

## Coherencia y memoria

`MemoryFabric` requiere un propietario que coordine escrituras. El caso
`contended` adquiere un mutex externo para el RMW lógico completo; los
lectores paralelos operan con RAM estable. No hay escritores simultáneos
sin coordinación ni se promete atomicidad x86 de 256 bits.

La prueba nueva verifica bytes, solapamientos, colas, páginas protegidas,
reglas compactas, XOR con base, páginas de 4 KiB, final de los 64 GiB,
undo, presupuesto, MMIO, invalidación de código/tablas y autoridad.

`resident_payload_bytes` y `metadata_bytes` miden QRAM. RSS y máximo RSS
pertenecen al proceso completo, incluido su arranque y los buffers del
experimento. Los escenarios de latencia y contención incluyen temporizadores;
sus percentiles son brutos. El tiempo amortizado de varios hilos no es una
latencia individual. Los percentiles sin muestras no son latencia cero.

## Regresiones y sanitizadores

Desde la raíz de Prime:

```bash
python3 experiments/ram_bus256/run_regressions.py \
  --out regresiones-bus256 --build-dir build-regresiones-bus256
python3 experiments/ram_bus256/run_regressions.py \
  --out sanitizadores-bus256 --build-dir build-sanitizadores-bus256 \
  --sanitizers
```

En un entorno con `ptrace`, LeakSanitizer puede rechazar la ejecución. La
corrida entregada conserva ese fallo y verificó ASan/UBSan con la detección
de fugas desactivada explícitamente. Para reproducir esa configuración usar
`--sanitizers --disable-leak-detection`; esa opción no prueba fugas. Ningún
fallo de sanitizador se ignora automáticamente.

La integración con la autoridad Éter real y la sintaxis host de
`AndroidBootSession` se reproducen con:

```bash
bash experiments/ram_bus256/verify_integration.sh
```

Este script prepara los encabezados privados con el verificador existente;
no modifica ni sustituye el proveedor. La comprobación sintáctica no genera
una APK ni ejecuta Android.

## CMake y selección de ancho en Prime

El proyecto normal y la entrada Android admiten:

```bash
cmake -S . -B build-prime-256 -DREVERSE_WINDOWS_RAM_BUS_BITS=256
```

Los valores permitidos son 64, 128 y 256; por defecto, 256. El módulo común
aplica el mismo define a todas las unidades de traducción. No combinar
bibliotecas compiladas con anchos diferentes dentro del mismo ejecutable.

Para el experimento también existe CMake independiente:

```bash
cmake -S experiments/ram_bus256 -B build-bus-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-bus-cmake -j2
ctest --test-dir build-bus-cmake --output-on-failure
```

Estas entradas CMake se entregan para integración; la ejecución registrada
utilizó compilación directa porque CMake no estaba instalado en el servidor.

## Archivos de evidencia

- `raw.jsonl`: mediciones individuales y verificación.
- `summary.json`: mediana, mínimo, máximo y desviación absoluta mediana.
- `environment.json`: compilador, flags, arquitectura, afinidad, semillas y hashes.
- `compile_commands.json`: compilaciones exactas.
- `commands.jsonl`: orden y comando de cada ensayo.
- `correctness.log`: resultado de las tres pruebas de bytes.

En el ZIP de entrega los resultados ya ejecutados se encuentran en
`evidencia/`. Los commits experimentales se restauran desde `fuentes/`;
las diferencias respecto de ESP.12.3–QRAM están en `parches/`.

No se midieron Android/NEON, temperatura, consumo, arranque de Windows ni
pasos por segundo del instalador. La optimización es experimental y los
controles de 64/128 bits quedan disponibles para repetir la comparación.
