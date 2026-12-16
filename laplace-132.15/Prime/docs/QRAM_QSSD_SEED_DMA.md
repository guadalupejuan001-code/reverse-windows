# QRAM → QSSD: conservar la receta de origen en DMA

## Contrato implementado

La autoridad de RAM sigue siendo `MemoryFabric` con `EtherStateRam` de MundoX.
El disco sigue siendo `QssdDisk`, con su journal, digest, commits, checkpoint y
`fsync` existentes. Este cambio permite conservar la semilla y la coordenada de
una página de origen en vez de intentar descubrir una receta usando la semilla
y la dirección del disco de destino.

`mundo_x::EtherSeedPageV1` describe exactamente una página de 4096 bytes mediante
semilla, coordenada inicial de palabra y hasta 128 correcciones XOR de 64 bits.
La proyección `ether_seed_word_v1` tiene una definición canónica compartida por
QRAM y el codec QSSD. Sus constantes y aritmética son parte del contrato de la
versión 1; una fórmula futura debe usar otra versión.

El descriptor es un valor que posee sus metadatos. No contiene punteros a páginas,
referencias a vectores mutables ni una autorización para usar RAM vieja como si
fuera actual. La adquisición requiere el mismo propietario serializado de la VM
y los mismos lectores detenidos que el acceso DMA existente. No introduce una
generación en cada escritura de CPU ni nuevas reglas para leer RAM en paralelo.

El controlador captura primero los bytes mediante su lectura DMA normal. Después
adquiere los descriptores elegibles, y entrega ambos al disco. QSSD valida el
descriptor, reconstruye sus 4096 bytes y compara todos los bytes con el operando
DMA capturado. Sólo una coincidencia completa permite escribir la receta. Una
versión desconocida, correcciones malformadas, un descriptor obsoleto o un fallo
del proveedor mantienen la ruta de bytes y dejan un contador observable.

Antes de consultar a RAM, un filtro lee únicamente los primeros 16 bytes de cada
página ya capturada. Si son cero, omite el hint. Es una heurística de selección:
no supone que el resto sea cero y no cambia el operando. Puede omitir una receta
válida cuyo prefijo haya sido puesto a cero; el encoder normal sigue examinando
la página completa y conserva exactamente su cola.

Los bytes DMA siguen siendo la autoridad. Se conservan las materializaciones y
copias actuales: esta entrega no es zero-copy.

Hints consecutivos pueden compartir un único registro de rango si tienen la
misma versión, semilla, coordenada y correcciones, y si cada página capturada
coincide byte por byte con la proyección validada. Cada página cuenta como
aceptada y verificada. Ante un descriptor diferente o bytes diferentes, el grupo
termina y la página pendiente se evalúa por separado. No se ignoran hints
malformados ni obsoletos por estar entre páginas repetidas.

Para un hint sin continuación idéntica, un candidato Raw ya presente en el índice
de deduplicación hace preferir el encoder anterior. El hit de hash sólo selecciona
esa ruta: el `memcmp` completo existente sigue siendo necesario antes de escribir
un `Reference`. Así una copia de una sola página no reemplaza innecesariamente
una referencia de 56 bytes por un registro Seeded de 74 bytes.

## Alcance

La integración activa está en los controladores AHCI y NVMe de lectura/escritura
conectados por `PcMotherboardC06`. El backend debe anunciar soporte de hints;
`QssdDisk` lo hace cuando su escritura Seeded está habilitada. Los demás
`BlockDisk` conservan el comportamiento normal mediante los métodos virtuales
por defecto.

Se consideran comandos cuyo destino y longitud completos están alineados a
4096 bytes. Dentro de cada segmento DMA se ofrecen únicamente páginas de origen
completas, alineadas y coincidentes con una página completa del destino. Una
página fragmentada entre varios PRDT o segmentos no se recompone para inferir
procedencia. El comando AHCI sigue partiéndose en transacciones de hasta 4 MiB;
los offsets de hints se ajustan a esas mismas transacciones. NVMe conserva su
límite de transferencia y su commit por comando.

La extracción rechaza antes de copiar metadatos:

- Páginas fuera del perfil Seeded, cero/uniformes o direcciones parciales.
- Más de 128 correcciones, almacenamiento denso, conectores, spill y referencias
  a medios.
- Ventanas de dispositivo y páginas que intersecten bindings cuánticos.

La exclusión de bindings no lee ni mide el estado cuántico. El bus RAM de 256
bits, la capacidad lógica de 64 GiB y el perfil sin spill conservan sus reglas.
Este cambio no agrega una autoridad alternativa ni modifica C08/VRAM.

## Persistencia

El journal ya admitía un registro `Seeded` que almacena semilla y coordenada.
Se reutiliza ese formato sin migración de disco: la coordenada almacenada puede
ser la de la RAM original, aunque la semilla y la dirección del disco sean
diferentes. El lector no necesita conservar la RAM ni conocer su semilla actual.

El digest se sigue calculando sobre los bytes completos que se escriben. El
registro usa el mismo footer, la misma transacción `Commit`, el mismo `fsync` y
la misma publicación de la vista qSSD. Una escritura parcial posterior decodifica
la página anterior y modifica sólo los bytes solicitados. Reopen, checkpoint y
compactación siguen usando el codec existente.

Una receta de coordenada sin correcciones ocupa 18 bytes de payload. Su registro
completo ocupa 74 bytes, antes del registro `Commit` compartido de 56 bytes por
transacción. No se deben confundir esos 18 bytes con el tamaño total de archivo,
el volumen de DMA, memoria residente ni trabajo de verificación.

## Telemetría

`QssdAhci::Evidence::seed_hints` y `QssdNvme::Evidence::seed_hints` registran los
intentos durante el DMA, incluidos comandos que puedan fallar más tarde.

| Campo | Significado |
| --- | --- |
| `considered_pages` | Páginas alineadas consideradas antes del filtro de prefijo |
| `acquired_pages` | Descriptores obtenidos y copiados al operando |
| `unavailable_pages` | Proveedor respondió que la página no era elegible |
| `provider_failures` | Excepción en la adquisición opcional; se conservaron bytes |
| `zero_prefix_skips` | Prefijos de 16 bytes cero omitidos sin consultar a RAM |

`QssdDisk::seed_hint_stats()` cuenta sólo transacciones que terminaron su commit.
No está persistido como parte del disco: describe la sesión del proceso actual.

| Campo | Significado |
| --- | --- |
| `offered_pages` | Hints recibidos por las escrituras confirmadas |
| `accepted_pages` | Hints completos cuya proyección coincidió con todos los bytes |
| `invalid_pages` | Formato, correcciones, alineación u orden del lote inválidos |
| `mismatch_pages` | Descriptor válido que no representaba los bytes capturados |
| `verified_bytes` | Bytes reconstruidos y comparados, incluso los que no coincidieron |
| `recipe_bytes` | Payload de recetas aceptadas escrito al journal |
| `record_bytes` | Payload y envoltura reales de registros aceptados, sin el Commit compartido |
| `skipped_dedup_hints` | Hints válidos sin continuación idéntica que dejaron el candidato hash a la ruta anterior |

En un grupo de páginas idénticas `accepted_pages` cuenta todas las páginas,
mientras `recipe_bytes` y `record_bytes` cuentan la única receta y el único
registro almacenados. `verified_bytes` cuenta el operando completo comparado;
la proyección reconstruida puede reutilizarse para comparar páginas idénticas.

Para medir el ahorro total se deben comparar `stats().physical_bytes` e
`io_stats().write_bytes` en ejecuciones equivalentes. El número de páginas
elegibles durante un arranque de Windows todavía necesita una captura real;
estos contadores permiten comprobarlo sin inferirlo de un benchmark sintético.

## Verificación y benchmark

Los targets CMake son `reverse_windows_qram_qssd_seed_dma_test` y
`reverse_windows_qram_qssd_seed_dma_bench`. El test usa la autoridad QRAM real,
registros de controlador, colas NVMe/PRDT AHCI y el backend QSSD real.

Cubre datos cero, coordenadas, correcciones dispersas y datos densos; semilla y
coordenada de origen distintas del disco; RAM por encima de 4 GiB; DMA fragmentado;
escritura parcial posterior; descriptor obsoleto y siete clases de descriptor
malformado; fallo opcional del proveedor; exclusión de bindings y ventanas;
reopen sin sidecar y con checkpoint; y un comando AHCI que cruza el límite de
transacción de 4 MiB. Compara los bytes resultantes con la ruta anterior y exige
el mismo número de commits y llamadas `fsync`.

Incluye una página generada con sus primeros 16 bytes puestos a cero y cola no
cero, rangos interrumpidos por hints inválidos u obsoletos, copias de una página
con Raw preexistente, páginas generadas repetidas y modificaciones parciales de
un miembro del rango. Las pruebas comparan también el agregado XOR del disco.

El benchmark recibe `[repeticiones] [comandos] [paginas_por_comando]`, por defecto
`5 8 64`. Alterna el orden de ambas rutas. La región medida incluye la preparación
de cada comando, sus accesos al controlador, lectura DMA, adquisición/verificación
del descriptor, codificación, escritura del journal y `fsync`. La creación del
volumen y la preparación del corpus quedan fuera. Cada trial verifica todos los
bytes, tanto en caliente como después de cerrar y reabrir.

Emite JSONL por controlador y tipo de datos, con medianas de tiempo, bytes
efectivamente escritos, DMA, sync y contadores. Usa el directorio temporal de
`std::filesystem`, por lo que `TMPDIR` permite elegir el filesystem de prueba:

```sh
TMPDIR=/ruta/en/disco ./reverse_windows_qram_qssd_seed_dma_bench 5 8 64
```

Los corpus `repeated` y `repeated_existing` copian la coordenada de una página a
varias páginas RAM mediante `try_copy_compact_page`; ambos preservan la receta
real de RAM. El segundo crea además un Raw deduplicable antes de medir. Ejecutar
con una página por comando permite comparar el caso de `Reference` individual.

Hay un coste adicional de filtrar cada página candidata y consultar elegibilidad
para las que conservan un prefijo no cero. En páginas cero o densas la ruta no
reduce el journal.
Un tmpfs permite observar el coste de CPU pero no representa latencia de flash;
una prueba en filesystem con `fsync` sigue sin representar por sí sola el
almacenamiento del teléfono ni el tiempo de arranque de Windows. El resultado
debe publicarse por corpus y plataforma, con las regresiones que aparezcan.
