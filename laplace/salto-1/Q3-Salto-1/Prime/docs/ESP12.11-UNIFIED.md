# Prime ESP.12.11: JIT y fixes A/B/C integrados

Esta revisión reúne dos entregas que partían de ramas diferentes. El número
esp.12.10 no acreditaba la presencia de los fixes publicados en paralelo como
esp.12.8-qram256-fixes.1. La comparación de sus fuentes y APK confirmó que A,
B y la ampliación C a 32.768 entradas faltaban en esp.12.10.

## Identidad y procedencia

La nueva APK es `0.8.0-esp.12.11-unified`, versionCode **52**, ABI
`arm64-v8a`, application ID `com.reversewindows.android.eter.qramlab.esp124`.
El manifiesto empaquetado registra los commits finales compilados y el lock
de dependencias. Las bases de esta integración son:

| Entrega | Prime | Mundo X |
| --- | --- | --- |
| esp.12.10-ether-jit | `8e40948852f73ce51d62631d2296460273eb8c27` | `977efd21f08cab1a6fa62ab4929f68c3fef83cf8` |
| esp.12.8-qram256-fixes.1 | `93cab35532851d8e740ef31e13d95296a4830a05` | `f98b62e7da8765b5e7879f7878f992cca872fcd0` |

La integración se realiza sobre una copia aislada de esp.12.10. Conserva las
entregas originales y sus fuentes, las banderas diferidas, fusiones exactas,
chaining con validaciones y fallback del JIT, QRAM por semilla, bus de 256 bits,
lecturas de reglas generadas y el diagnóstico de arranque de esp.12.9.

## Fix A: métricas incrementales de cambios QRAM

`BasisPage` conserva `has_changes` y `payload_bytes`. Las transiciones de una
página actualizan los contadores atómicos `pattern_delta_pages` y
`pattern_delta_bytes`; las lecturas de esos dos campos de `metrics()` no
recorren el mapa de páginas.

Se mantiene la sincronización existente del propietario de la sesión y del
bus. Los atómicos no autorizan a leer todo el estado vivo concurrentemente.
`backing_cache_bytes()` conserva su recorrido acotado por slots de backing;
por ello, la afirmación O(1) corresponde a los contadores de deltas y no a
cualquier posible configuración de todo el reporte.

## Fix B: captura protegida y publicación independiente

La captura tipada se realiza en el propietario de la VM con su bloqueo
existente. La instantánea conserva valores propios, sin referencias al estado
mutable de CPU, RAM o dispositivos. Después, un `ScheduledExecutorService`
de un hilo serializa, recopila las muestras Android y escribe el diagnóstico.
Se limita la solicitud periódica pendiente y se verifica la identidad de
sesión para descartar publicaciones atrasadas. Las observaciones ordinarias
se agrupan en un máximo de una activa y una pendiente; las reemplazadas se
liberan. Las publicaciones explícitas de parada, error o exportación
conservan su orden y no permiten que un checkpoint retroceda.

Los lectores de bugcheck, el registro de progreso y los checkpoints de
esp.12.9 permanecen conectados. Las nuevas firmas JNI separan captura,
serialización y liberación; el publicador libera la instantánea incluso si
la publicación termina con un error.

`host_phase` describe el trabajo diagnóstico del host por separado de `phase`.
`worker_timing.diagnostic_capture_us` mide el coste que permanece en el
trabajador; `diagnostic_us` mide publicación asíncrona y puede solaparse con
`step_us`. No se deben sumar como tiempos exclusivos.

## Fix C: 32.768 entradas por procesador

La caché usa 8.192 conjuntos de cuatro vías. Se conserva su asignación
diferida, admisión, invalidación y el nuevo encadenamiento de esp.12.10.
`ether_arm64.x86_virtual_space.translated_block_capacity` debe mostrar
**32768** en el backend ARM64, y el manifiesto de la APK declara el mismo valor.
La reserva real depende de los conjuntos visitados y se informa mediante
`allocated_sets` y `cache_metadata_bytes`; el código ejecutable consume
memoria adicional. La evidencia de esta revisión mide el ABI actual, que
incluye los campos añadidos por el JIT.

## Verificación y uso de resultados

El paquete de entrega contiene la regresión de métricas y su escaneo
independiente de referencia, la prueba de instantáneas y publicación Java,
la regresión de bugcheck/blackbox/checkpoint y la ejecución del JIT AArch64.
Los recibos identifican las fuentes probadas y los comandos reproducibles.

Los resultados históricos del banco esp.12.10 siguen siendo de esa versión.
Las mediciones etiquetadas esp.12.11 identifican sus propias fuentes y su
capacidad 32768. Las pruebas bajo QEMU ejecutan las instrucciones AArch64
emitidas, pero sus tiempos no representan la velocidad del teléfono.

La compilación y las pruebas sintéticas no acreditan un arranque completo
de Windows ni una ejecución real de esta APK en Android. Para comparar el
próximo JSON deben mantenerse la semilla, el medio y el mismo punto de
avance del huésped.

## Compilación

Usar `scripts/construir-apk.sh` con SDK 35, NDK r27c, JDK 17 o compatible,
CMake y las dependencias OpenSSL/libtpms ARM64 fijadas. Las variables del
procedimiento reproducible en `docs/ESP12.10-ETHER-JIT.md` siguen vigentes;
la ruta de salida debe usar el nuevo nombre de esp.12.11 y apuntar a un
archivo nuevo fuera del checkout. La versión se extrae de
`android/app/build.gradle`. El estado de firma existente se reutiliza por
referencia y sus claves privadas no se incluyen en el paquete.
