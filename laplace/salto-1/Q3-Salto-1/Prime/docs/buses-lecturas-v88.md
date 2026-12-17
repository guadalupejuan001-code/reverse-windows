# Buses y lecturas v88 — integración sobre v87

Esta revisión implementa capacidades PCIe, transferencias más amplias y lecturas
por reglas con un límite comprobado. Su base exacta es Prime
`7406af325eb63084f9d765abe97a3a755664d71e` y Mundo X
`1969c8bf6f216ca862e3224721bc9856e63b4159`. El nuevo código canónico de Mundo X
está fijado por `config/dependencies.lock.json`; las comprobaciones de identidad
del compilador siguen siendo obligatorias.

## Cambios de ejecución

| Ruta | Implementación | Valor por defecto |
|---|---|---|
| RAM CPU/DMA | Transporte seleccionable 64/128/256/512 bits. ARM64 dispone de cuatro vectores NEON de 128 bits para el operando de 64 bytes. Un acceso de 32 bytes sigue accediendo exactamente a 32 bytes. | 256 bits |
| QRAM con reglas y correcciones | Una pasada por las correcciones para reconstruir hasta 4096 bytes, con tratamiento exacto de bordes y cruces de página. | Activado por el perfil APK existente; CMake genérico requiere `REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON`. |
| GPU C08 | Endpoint PCIe v2 con enlace virtual Gen5 ×16, MPS/MRRS configurables y contabilización de las transferencias RAM↔VRAM completadas. | Activo |
| NVMe | Endpoint PCIe v2 con enlace virtual Gen5 ×4, enlazado después de MSI-X. MDTS=8: máximo 1 MiB con página mínima de 4 KiB. | Activo |
| Servicio NVMe | Hasta cuatro comandos y 1 MiB por turno. Una solicitud que no cabe conserva prioridad para el siguiente turno. | Activo |
| DMA NVMe con referencias | Une regiones contiguas tras validar el rango completo; conserva referencias y offsets por fragmento de página. Si falta la validación, mantiene la copia por página. | Activo cuando el rango es válido |
| Transporte VRAM 512 | Copia exacta de 64 bytes conectada a GpuVram y seleccionable para medirla frente a la copia del anfitrión. | Desactivado: las mediciones locales de la ruta completa no justifican sustituir la copia previa. |

La capacidad PCIe expresa la configuración y los límites del transporte virtual.
El plan de paquetes respeta MPS, MRRS y el límite de 4 KiB. Los movimientos de
datos siguen pasando por los callbacks reales, y sólo los completados alimentan
la contabilidad. No se fragmentan los commits durables de QSSD para simular
paquetes; el journal y las fences conservan su significado. El modelo no simula
PHY, créditos, entrenamiento ni tiempo de enlace y no afirma proporcionar el
ancho de banda físico de una tarjeta Gen5. Su JSON lo declara explícitamente.

La ruta de 512 bits es un operando de software; en ARM64 se ejecuta mediante
vectores NEON de 128 bits. Su disponibilidad no garantiza que sea más rápida.
El experimento VRAM requiere compilar con
`REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=ON` (APK:
`QRAM_EXPERIMENTAL_VRAM_BUS512=ON`). Después,
`GpuVram::set_bus512_enabled(true)` y
`GuestGpuC08::set_vram_bus512_enabled(true)` habilitan el experimento VRAM.
Las copias de otros tamaños y las de gran volumen usan la ruta del anfitrión.
El build por defecto elimina por compilación incluso la rama y los contadores
experimentales para no añadir coste a las lecturas pequeñas.

## Configuración y APK

El cambio no modifica la identidad de la aplicación, la clave de firma, el
formato de QSSD ni el perfil de 16 vCPU / QRAM Seeded de 64 GiB. El spill sigue
desactivado. Tampoco añade un controlador Windows Direct3D completo: los
paquetes Display/Render/Transport de la base mantienen su alcance existente.

Para el perfil recomendado de la APK:

```sh
QRAM_RAM_BUS_BITS=256 QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON \
  bash scripts/construir-apk.sh "$PWD"
```

Para medir la alternativa RAM512 se cambia sólo `QRAM_RAM_BUS_BITS=512`. El
ancho se define de manera uniforme para todas las unidades de compilación,
incluida QuantumRam. No se debe mezclar objetos de anchos diferentes. La
integración final de la APK debe usar las herramientas y firma del proyecto.

## Pruebas y reproducción

`cmake/BusReadTests.cmake` integra los contratos de anchura, lecturas, PCIe,
payload VRAM, DMA C08/NVMe y placa real C06. La prueba de placa utiliza ambos
accesos de configuración, CF8/CFC y ECAM, además de un movimiento RAM↔VRAM.
Las pruebas NVMe comprueban PRP contiguas y discontinuas, listas encadenadas,
errores, orden datos→CQ→MSI-X y ausencia de inanición por tamaño de solicitud.

```sh
cmake -S . -B ../build-buses-v88 -DCMAKE_BUILD_TYPE=Release \
  -DREVERSE_WINDOWS_RAM_BUS_BITS=256 \
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON
cmake --build ../build-buses-v88 --parallel 2 --target \
  reverse_windows_pcie_endpoint_test reverse_windows_vram_bus512_test \
  reverse_windows_gpu_pcie_dma_test reverse_windows_qssd_nvme_dma_test \
  reverse_windows_bus_board_integration_test reverse_windows_ram_bus_width_test \
  reverse_windows_ether_seeded_read_span_test
ctest --test-dir ../build-buses-v88 --output-on-failure --no-tests=error \
  -R '^reverse_windows_(pcie_endpoint|vram_bus512|gpu_pcie_dma|qssd_nvme_dma|bus_board_integration|ram_bus_width|ether_seeded_read_span)$'
```

Para comparar con la v87 intacta, en un anfitrión nativo:

```sh
python3 scripts/bench_buses_v88.py --baseline /ruta/Prime-v87 \
  --candidate "$PWD" --output ../mediciones-buses-v88 --require-arm64
```

El script comprueba las bases exactas, usa el mismo harness para cada pareja,
alterna el orden de ejecución y conserva todos los casos. RAM compara v87/256,
v88/256 y v88/512. NVMe mantiene Mundo X v87 en ambas variantes para aislar el
cambio de controlador, con memoria Seeded real y un control de memcpy. VRAM
compara la base, la ruta actual por defecto y la alternativa512. Los resultados
incluyen identidad, comandos, bytes, checksums y datos crudos; no miden el tiempo
de arranque de Windows ni el rendimiento térmico de un teléfono Android.

Los informes de la entrega separan los resultados locales de los obtenidos por
CI ARM64. La configuración por defecto sólo debe cambiar cuando las mediciones
de la ruta completa y del dispositivo de destino lo justifiquen.
