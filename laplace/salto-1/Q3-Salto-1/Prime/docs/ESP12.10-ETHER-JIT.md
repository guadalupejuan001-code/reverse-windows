# Prime ESP.12.10: integración segura del JIT Éter

## Base conservada

La APK usa `0.8.0-esp.12.10-ether-jit`, `versionCode 51` y el paquete
`com.reversewindows.android.eter.qramlab.esp124`. Parte de la entrega esp.12.8
(Prime `0e2df41ed45dd329453fc147cfe3b44886b0f5ea`, Mundo X
`0a1f905f5913f7138505c4dd3250e0da4cdc54e2`) más el trabajo de diagnóstico
esp.12.9 preservado en commits locales antes de editar el traductor.

Conserva QRAM por semilla, selección de semilla de 64 bits, bus de 256 bits,
lecturas de reglas generadas, lectura no invasiva del huésped, captura de
bugcheck por identidad PE/RSDS y registro de progreso. El manifiesto de la APK
identifica los commits efectivamente compilados mediante `source_commits`;
las revisiones anteriores describen su origen.

Al integrar se corrigió una incompatibilidad del trabajo esp.12.9: la sesión
ya entregaba `terminal_fault` y `firmware_write_operations`, pero el tipo de
muestra del registro aún no los declaraba. Ahora las escrituras de firmware
cuentan como progreso y los fallos terminales solicitan captura respetando su
presupuesto. Ambos valores quedan en la evidencia; esta corrección no modifica
el estado arquitectónico del huésped.

Una revisión puntual del trabajo de diagnóstico concurrente también conservó
correcciones pequeñas: sincronizar los bytes del checkpoint antes de publicarlo,
rechazar una captura no quiescente antes de leer campos de CPU, restringir la
búsqueda por RIP a la imagen que lo contiene y conservar la antigüedad original
de una captura reutilizada. Republicar la misma huella de pantalla ya no cuenta
como nuevo progreso. Los cambios del motor JIT se mantienen en su propio snapshot
fijado; no se incorporan automáticamente revisiones que aparezcan después.

## Alcance de las banderas diferidas

El estado pendiente de banderas se conserva dentro de cadenas nativas de
bloques que operan sobre registros. El enlace se activa cuando ya existe un
destino compilado compatible y se aplican sus guardas. Los bloques aislados
que regresan a C++ usan la ALU original para publicar las banderas al salir;
no se crea una descripción diferida para resolverla inmediatamente. También
se conservan las rutas anteriores de los bloques que acceden a RAM.

Por tanto, `lazy_flag_records` puede seguir en cero en un tramo sin cadenas
nativas válidas. Las fusiones de saltos y el tamaño de caché tienen contadores
y efectos independientes de ese ámbito. Esta revisión no habilita banderas
pendientes a través de retornos al dispatcher, lecturas de diagnóstico o
entregas de interrupciones.

## Cómo interpretar el próximo JSON

`ether_arm64` conserva sus campos anteriores y añade los siguientes contadores.
En el reporte de sesión este objeto corresponde al procesador de arranque;
`ether_coverage` continúa mostrando el trabajo agregado de los procesadores.

`ether_jit_totals` suma los contadores de JIT de todos los procesadores lógicos
iniciados. Su `scope` es `started_logical_processors_current_cpu_lifetimes`:
si un procesador recibe INIT y reinicia sus estadísticas, este objeto no
reconstruye su vida anterior. `logical_processors_counted` indica cuántos se
incluyeron. La contabilidad histórica de `ether_coverage` permanece separada.

| Campo | Unidad y significado |
|---|---|
| `lazy_flag_records` | Operaciones cuyo cálculo de banderas se difirió. |
| `lazy_flag_materializations` | Solicitudes que resolvieron al menos una bandera pendiente. |
| `lazy_flags_evaluated` | Bits de banderas pendientes efectivamente evaluados. |
| `lazy_flags_overwritten` | Bits pendientes reemplazados por otra operación sin evaluarlos. |
| `fused_test_branches` | Ejecuciones retiradas de la pareja exacta TEST y salto fusionada. |
| `fused_compare_branches` | Ejecuciones retiradas de la pareja exacta CMP y salto fusionada. |
| `chain_dispatches` | Entradas a ejecución con encadenamiento. |
| `chain_links` | Transiciones realizadas entre bloques en caché. |
| `chain_steps` | Pasos retirados en destinos encadenados después del primer bloque. |
| `chain_guard_exits` | Salidas del encadenamiento por sus condiciones de seguridad. |
| `unsupported_block_fallbacks` | Bloques rechazados por instrucciones fuera del subconjunto traducible. |

`x86_virtual_space.translated_block_capacity` debe informar al menos 8192 en
una CPU ARM64 con la caché nativa activa. Es capacidad por procesador; no es
un número de bloques ya compilados ni una reserva de memoria residente completa.

Las nuevas categorías son desgloses del trabajo del motor. No deben sumarse a
`guest_steps` ni a `translated_steps`. El tiempo `native_compile_ns` se compara
con la misma carga y progreso del huésped; reducir instrucciones de código
emitido no demuestra por sí solo que Windows arranque antes. Un fallback
conservador puede incrementar el trabajo del intérprete en algunos tramos.

Los valores de EFLAGS visibles en el diagnóstico, las excepciones y los puntos
de retorno al intérprete deben estar materializados. Las fusiones conservan el
resultado arquitectónico de TEST/CMP para cualquier lectura posterior de
banderas, incluso cuando el salto se decide directamente en ARM64.

## Compilación reproducible de la APK

Se requieren SDK Android 35, build-tools 35.0.0, NDK 27.2.12479018, un JDK que
admita `javac --release 17`, CMake y las dependencias OpenSSL/libtpms ARM64.
El script reutiliza las dependencias verificadas si se indican sus rutas;
en otro entorno puede construir las versiones fijadas en el repositorio.

Ejecutar desde el checkout restaurado, después de fijar sus dependencias y
guardar los cambios en commits:

```bash
export ANDROID_SDK_ROOT=/ruta/android-sdk
export ANDROID_NDK_ROOT=/ruta/android-ndk-r27c
export JAVA_HOME=/ruta/jdk
export QRAM_CMAKE=/ruta/cmake
export PRIME_OPENSSL_ROOT=/ruta/openssl-arm-sdk
export PRIME_LIBTPMS_ROOT=/ruta/libtpms-arm-sdk
export QRAM_SIGNING_STATE_DIR=/ruta/estado-de-firma-existente
export QRAM_RAM_BUS_BITS=256
export QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON
export QRAM_BUILD_JOBS=2
export QRAM_BUILD_DIR=/ruta/salida-build
export QRAM_APK_OUTPUT=/ruta/entrega/REVERSE-Windows-Prime-0.8.0-esp.12.10-ether-jit-arm64-v8a.apk
python3 scripts/verify_deps.py
bash scripts/construir-apk.sh
```

El directorio de salida debe estar fuera del checkout. La ruta de APK debe ser
nueva y su directorio padre debe existir. Para actualizar una instalación
anterior deben coincidir paquete y certificado; el estado privado de firma
se reutiliza sin incluir claves en los paquetes de fuentes o evidencia.

El script conserva los comandos nativos completos, flags comprobados a partir
de CMake y `compile_commands.json`, versiones de herramientas, manifiestos,
símbolos y ELF sin strip. Verifica las firmas JNI contra los headers generados
por `javac`, el ABI ARM64, el alineamiento y la firma APK. La identidad de los
commits se lee del checkout y del lock, sin sustituirla por el nombre de versión.

## Alcance de validación

La regresión de diagnóstico se reproduce con el mismo checkout y lock:

```bash
cmake -S . -B ../build-jit-integration -DCMAKE_BUILD_TYPE=Release \
  -DREVERSE_WINDOWS_GLES_GUEST=OFF -DBUILD_TESTING=ON \
  -DREVERSE_WINDOWS_RAM_BUS_BITS=256 -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON
cmake --build ../build-jit-integration --parallel 2 --target \
  reverse_windows_windows_bugcheck_capture_test reverse_windows_windows_bugcheck_session_test \
  reverse_windows_boot_black_box_integration_test
ctest --test-dir ../build-jit-integration --output-on-failure \
  -R '^reverse_windows_(windows_bugcheck_|boot_black_box_integration)'
```

La prueba de sesión exporta JSON de perfiles `seeded`/`packed`, con dos bases
KASLR y una identidad no admitida. Comprueba los campos nuevos y que el agregado
cuente solamente el procesador iniciado del fixture. Conserva los reportes en
el directorio de build.

El checkpoint exacto de texto se puede verificar sin Android:

```bash
mkdir -p ../build-checkpoint/classes ../build-checkpoint/reports
javac --release 17 -encoding UTF-8 -d ../build-checkpoint/classes \
  android/app/src/main/java/com/reversewindows/android/VmDiagnosticCheckpoint.java \
  tests/VmDiagnosticCheckpointTest.java
java -cp ../build-checkpoint/classes com.reversewindows.android.VmDiagnosticCheckpointTest \
  ../build-checkpoint/reports
```

Las pruebas de banderas y de instrucciones emitidas se deben ejecutar sobre
el mismo snapshot que se compile. Las pruebas host de captura de bugcheck y
de checkpoint comprueban que la integración de diagnóstico se conserve.
Una prueba sintética de UEFI contiene código de prueba, no Windows, y no
demuestra que el instalador haya progresado.

La evidencia de entrega distingue ejecución host, ejecución de instrucciones
ARM64 en el banco, compilación Android y ejecución de Windows en un teléfono.
El JSON de una corrida posterior del Galaxy es necesario para medir cobertura
y velocidad en el arranque real.
