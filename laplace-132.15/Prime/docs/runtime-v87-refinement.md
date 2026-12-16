# Runtime v87: Mundo X, Éter y continuidad QRAM–QSSD

Esta revisión continúa la integración GPU v86 (`05710a756dce05b142445405b3cfbebf6df5068f`)
y el runtime Mundo X de la captura de Windows Setup
(`5510a3f3a9bb4487cee7a42dfb34b9894bf7b339`). Su objetivo es reducir trabajo
repetido en rutas que ya ejecuta la máquina y conservar la representación de
origen al transportar páginas de RAM al disco.

## Autoridades y límites

| Componente | Dueño de la implementación | Función en esta entrega |
|---|---|---|
| CPU x86 y Éter ARM64 | Mundo X, `pc-android/native` | Decodificación, caché, ejecución y retiro exacto |
| InfiniteCore y registro conjunto | Mundo X, `native/include/mundo_x` | Operadores específicos de estado, CI y correcciones de 1024 bits |
| QRAM Seeded | `EtherStateRam` y `MemoryFabric` canónicos | Reglas de coordenadas, excepciones y exportación de una descripción de página |
| QSSD | Adaptador Prime y StateBus fijado | Journal, digest, commit durable y selección de representación |
| AHCI y NVMe | Adaptadores Prime | DMA del operando y transferencia opcional de su descripción |
| C08 y pantalla | Integración v86 | Scanout y perfiles GPU existentes |

El registro conjunto ocupa 128 bytes para 1024 bits de base. Las operaciones
concretas que ya implementa se conservan; su tamaño no es una tasa de ejecución
ni demuestra acelerar cualquier programa. La VRAM cuántica C08 y la RAM Seeded
comparten infraestructura canónica, pero mantienen contratos de acceso distintos.

## 1. Metadatos JIT proporcionales a lo decodificado

La caché anterior materializaba ocho `Block` de dieciséis instrucciones por
conjunto, incluso al consultar código no traducible. Cada conjunto ocupaba
15.440 bytes en el ABI Linux de 64 bits medido. El consumo de la captura se
reproduce exactamente mediante `16 * 65624 + 93443 * 15440 = 1443809904` bytes.

El descriptor de entrada conserva su dirección, identidad, validación, bytes,
enlaces y handle de código. El payload decodificado se adquiere sólo cuando el
bloque es traducible. Las invalidaciones positivas reutilizan ese payload;
un nuevo resultado negativo lo libera. Mover un probe a una entrada admitida
transfiere la propiedad del payload y mantiene la contabilidad de su caché.

Se conservan cuatro vías, admisión por reutilización, validación de mappings,
permisos y versiones, y las transiciones de protección RW/RX de la arena. El
gobernador de 512 MiB sigue siendo un muestreo periódico en una frontera segura,
no un límite de asignación estricto. Ahora cuenta los payloads dinámicos además
de los descriptores. La memoria del allocator y la arena ejecutable se informan
por separado de esta contabilidad estructural.

Las pruebas cubren entradas vacías, negativos de 32/64 bits, fallos de asignación,
reutilización, admisión/movimiento, invalidación positiva/negativa, limpieza y
ejecución guest. El caso extremo con todas las entradas y todos los probes
positivos también se mide: el diseño no garantiza ahorro en cualquier población.

## 2. Reutilización validada de MULX/ADCX/ADOX

La ruta reconocida de CI vuelve a usar el análisis de hasta dieciséis sitios.
Cada intento sigue resolviendo la dirección ejecutable con los permisos actuales.
La dirección física y una versión observada no nula permiten reutilizar la
rotación de acumuladores y la última instrucción. Un cambio de código fuerza
otra comparación de los 120 bytes de la secuencia.

Los operandos RAM se leen de nuevo. Se mantienen flags, estados de fallo, pasos,
ciclos y el presupuesto del despacho. La caché no guarda resultados aritméticos.
`mulx_adx_code_cache_hits` cuenta análisis reutilizados; una validación posterior
de datos todavía puede rechazar la ejecución, por lo que un hit no equivale a
una cadena retirada. `mulx_adx_chain_batches` conserva ese significado.

Las pruebas comparan el resultado con pasos escalares y con la ruta de batch sin
reutilización, incluyendo cambios de CR3 y mappings, NX, permisos de lectura,
MMIO, fronteras de página, automodificación, versiones desactivadas y reset.

## 3. Conservar una regla de origen durante DMA

`EtherSeedPageV1` es un valor propio: versión, semilla, coordenada inicial y hasta
128 correcciones XOR ordenadas. No contiene punteros a memoria mutable. Sólo
se ofrece para una página completa y alineada del campo Seeded, sin bindings
cuánticos, páginas densas, proveedores de medios, conectores ni spill.

AHCI/NVMe obtienen este valor después de capturar el operando DMA, bajo el mismo
contrato de propiedad de la máquina. QSSD reconstruye **los 4096 bytes completos**
y los compara con ese operando antes de admitir la receta. Un descriptor inválido
o antiguo vuelve a la codificación normal y queda contado. El prefiltro de ceros
selecciona si merece la pena pedir un hint; nunca describe el resto de la página
ni reemplaza la validación de los datos.

La receta usa el formato Seeded v1 que el journal ya almacenaba. El primer montaje
mantiene el buffer DMA y el digest persistente, así como el commit y `fsync`.
Las recetas idénticas de hints contiguos forman un rango únicamente después de
comparar cada página. Un candidato Raw deduplicable conserva el camino anterior
para un hint aislado; el hash nunca sustituye a la comparación de contenido.
Conservar el origen permite una representación compacta cuando el contenido
proviene de otra semilla o coordenada. Las páginas arbitrarias siguen requiriendo
otra representación; este cambio no implica comprimir cualquier dato.

La proyección de coordenadas v1 vive ahora en Mundo X y se consume desde QRAM y
el codec. Sus constantes y aritmética forman un contrato persistente: cualquier
cambio futuro requiere otra versión, sin reinterpretar journals existentes.

## Evidencia visible en las capturas

- JIT: `cache_header_bytes`, `decoded_block_payload_bytes`,
  `decoded_block_payloads`, además del total, arena, compilaciones y trims.
- Criptografía: checks completos e hits de estructura en CPU de arranque y APs.
- DMA: páginas consideradas, adquiridas, omitidas por prefiltro, no disponibles
  y fallos del proveedor.
- QSSD: hints ofrecidos/aceptados/rechazados, bytes verificados, bytes de receta
  y bytes reales de registros Seeded sin el Commit compartido. Estos contadores
  de disco sólo se publican tras una escritura comprometida. `skipped_dedup_hints`
  identifica pistas que conservaron la búsqueda de una referencia anterior.

Los bytes lógicos, los bytes de journal y el tiempo de host siguen siendo medidas
distintas. La comparación del teléfono debe usar un tramo de trabajo guest
equivalente y progreso observable de Windows, junto con PSS, temperatura,
compilaciones, trims, aciertos y actividad del disco.

## Reproducción y criterios de aceptación

La rama de integración incluye `integration/restore-runtime-v87.py`. Reconstruye
la fuente v86 desde el archivo preservado, obtiene el commit canónico exacto de
Mundo X, aplica el parche de Prime y verifica SHA256, árboles y commits. No se
compilan los archivos antiguos de la raíz del repositorio portador del archivo.

`scripts/bench_runtime_v87.py` requiere AArch64 nativo y árboles limpios. Compila
el mismo harness de anillos contra ambos runtimes y alterna ejecuciones de 4096,
8192, 16384 y 32768 bloques. Publica muestras, compilador, arquitectura, hashes,
tiempo frío/caliente, memoria y comprobaciones exactas de registros/flags/pasos.
La distribución de positivos y negativos tiene su propio benchmark de metadata.

MULX y DMA comparan controles OFF/ON, con operandos y durabilidad idénticos. DMA
reabre el journal y verifica cada byte fuera del cronómetro. El filesystem del
runner se registra; sus latencias no representan automáticamente la flash del
teléfono. Un experimento separado compila la devolución de un backedge de CI al
dispatcher (`MUNDO_X_ETHER_CHAIN_CI_HANDOFF=1`). La ruta predeterminada conserva
el chaining anterior hasta disponer de evidencia nativa suficiente.

La compilación Android mantiene QRAM Seeded de 64 GiB lógicos, bus de 256 bits,
spill desactivado, topología de 16 vCPU y reloj de trabajo de 32 millones de pasos
por segundo. La APK v87 usa un paquete separado: no migra los datos privados ni
el estado RAM de otras versiones. Los controladores Windows v86 siguen siendo
los paquetes probados para este protocolo; su carga real y la aceleración 3D
completa del escritorio requieren validación/desarrollo guest adicional.
