# Presentación C08 por páginas físicas del invitado

## Estado de integración

El anfitrión implementa `RWGPU_PRESENT_RAM` (comando 29, capacidad
`RWGPU_CAP_PRESENT_RAM`). El miniport de pantalla conserva su ruta BAR normal
por defecto. La nueva ruta del miniport requiere compilar con:

```powershell
.\build.ps1 -DisplayDmaPresent -TestSignDrivers
```

Esta opción debe validarse con el WDK y dentro del Windows invitado antes de
usarla como configuración habitual. Las pruebas C++ del anfitrión verifican
el protocolo y el núcleo portable que agrupa los rectángulos; no sustituyen
la compilación, instalación, firma y ejecución del controlador en Windows.

Para ejecutar la validación de compilación desde una consola de desarrollador
Visual Studio x64:

```powershell
.\validate-display.ps1 -OutDir .\out-display-validation
```

Este comando compila y enlaza las variantes `PRIME_DISPLAY_DMA_PRESENT=0` y `1`
con la misma función de compilación. Comprueba el formato PE x64/native y que
solo la variante DMA importe las funciones de MDL y memoria contigua. También
construye el paquete Display DMA con firma de prueba, comprueba sus hashes y
registra `display_dma_present=true` en su manifiesto firmado. Los informes
`display-build-validation.json` y `display-ci-validation.json` distinguen esa
evidencia de una ejecución del controlador: `guest_runtime_validated` sigue
siendo `false`. La validación no instala controladores en el equipo anfitrión.

## Movimiento de datos

El miniport compone los movimientos y rectángulos sucios en su superficie
`NonPagedPoolNx`, como antes. En la opción nueva, las llamadas que antes
escribían cada fila en la BAR solamente registran los intervalos modificados.
Al terminar la composición, filas consecutivas con el mismo intervalo forman
un rectángulo. Más de 256 rectángulos se convierten en un rectángulo envolvente
de la superficie final, manteniendo el resultado exacto y la metadata acotada.

El descriptor contiene el modo, el tamaño y desplazamiento inicial de la
superficie, una lista de direcciones de páginas físicas del invitado y los
rectángulos. La superficie puede ocupar páginas físicas no contiguas. Un MDL
construido para esa memoria no paginada proporciona sus PFN. Solo el buffer de
metadata se reserva físicamente contiguo. Su tamaño se calcula a partir de los
PFN de la superficie y la capacidad de 256 rectángulos, con un límite de 64 KiB,
y se reutiliza durante la vida del adaptador. La validación del modo y del
tamaño de la superficie precede a la creación de los MDL.

Las direcciones del protocolo son **direcciones físicas del invitado de C08**.
No son direcciones virtuales de Windows, direcciones del anfitrión ni un mapeo
DMA genérico de Windows para dispositivos físicos con IOMMU. No se usa
`MmGetPhysicalAddress` para sustituir la API de mapeo DMA de otro adaptador.

El anfitrión toma una copia completa del descriptor, verifica tamaños, modo,
páginas de RAM ordinaria y rectángulos, y construye una lista de lecturas.
Páginas físicamente consecutivas forman un único tramo cuando el destino
también es contiguo. Lee únicamente los bytes de los rectángulos solicitados
en un buffer temporal acotado. Después publica los píxeles y sus regiones
sucias en el scanout independiente de C08. Un error de lectura o validación
anterior a esa publicación conserva la imagen y su seguimiento de cambios.

La terminación del ticket es síncrona: todos los bytes de la superficie y el
descriptor se han consumido cuando el comando retorna. El miniport mantiene
el mutex del adaptador, las dos asignaciones y sus MDL durante ese intervalo.
La parada no puede liberarlos antes de terminar el comando. Las barreras de
memoria rodean la entrega y lectura de terminación del ticket. El anfitrión no
retiene punteros del invitado para un frame posterior.

## Compatibilidad y observación

El driver comprueba la capacidad nueva y el estado de bus master. Si el
anfitrión es anterior, la reserva falla o un comando nuevo falla, mantiene o
recupera la presentación por BAR. Tras recuperar correctamente la propiedad en
una transición a D0, vuelve a intentar inicializar DMA si no disponía de sus
asignaciones; no repite la reserva por cada frame. Las rutas de pantalla del sistema y
transferencia POST conservan el comportamiento anterior. La capacidad de
presentación no anuncia aceleración Direct3D ni cambia la topología PCIe.

La telemetría del dispositivo añade `ram_presentations`, `ram_present_bytes`,
`ram_present_dma_spans` y `ram_present_metadata_bytes`. En una presentación por
esta ruta, los bytes de píxeles no deben aumentar
`gpu_framebuffer_mmio_writes`; solo se escriben los registros del comando.

La prueba `prime_gpu_dma_present_test.cpp` cubre páginas dispersas con inicio
desalineado, rectángulos sucios contra una imagen de referencia completa,
bus master desactivado, descriptores truncados, direcciones MMIO y fuera de
rango, rectángulos inválidos, publicación atómica y agrupación de páginas
contiguas. También verifica el agrupador portable con conjuntos de 1080 filas.

## Contratos de Windows consultados

- [MmBuildMdlForNonPagedPool](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-mmbuildmdlfornonpagedpool): describe memoria no paginada ya estable; no se bloquea o desbloquea como si fuera memoria paginable.
- [MmAllocateContiguousMemorySpecifyCache](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-mmallocatecontiguousmemoryspecifycache): reserva persistente contigua y liberación con `MmFreeContiguousMemory`.
- [MmGetPhysicalAddress](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/nf-ntddk-mmgetphysicaladdress): advierte que no sustituye el mapeo DMA de un adaptador físico.
