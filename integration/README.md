# GPU v86: integración sobre el hito Windows Setup v82

## Base y alcance

Esta integración parte de Prime `7550097f353071e452109113d15f8f1e4dd8f13c`,
la fuente archivada de la APK v82. Conserva los cuatro commits fijados en
`config/dependencies.lock.json`, QRAM, QSSD, CPU y el reloj de trabajo.
La APK de prueba usa el identificador `com.reversewindows.android.eter.qramlab.gpu86`
(el script añade el sufijo al identificador base) y versión 86 para coexistir con
la v82. Las aplicaciones conservan datos privados independientes: instalar esta
APK no migra automáticamente el disco ni el estado de una VM en ejecución.

El objetivo entregado es una salida de pantalla C08 con ownership explícito,
un miniport de pantalla alternativo, más geometría en el UMD experimental y
diagnóstico de la selección PnP. **No constituye un controlador Direct3D general
ni demuestra aceleración 3D del escritorio de Windows.**

## Pantalla del dispositivo virtual

`RWGPU_CAP_SCANOUT` anuncia una extensión compatible con el protocolo existente.
El registro `DISPLAY_OWNED` diferencia la salida C08 de la salida del firmware.

| Operación | Contrato |
|---|---|
| `DISPLAY_ACQUIRE` (26) | Copia el framebuffer GOP actual a una superficie independiente C08 y publica ownership al finalizar. |
| `DISPLAY_RELEASE` (27) | Libera la superficie C08; la captura vuelve al GOP que sigue existiendo. |
| `PRESENT_VRAM` (28) | Copia una imagen BGRX de VRAM lógica al scanout adquirido; valida rango, tamaño y modo antes de modificar píxeles. |
| BAR0 con ownership | Lee/escribe los píxeles C08; las escrituras de BasicDisplay al GOP no los pisan. |
| BAR0 sin ownership | Mantiene el alias GOP de la base v82. |

El tamaño está limitado al BAR de 16 MiB y al máximo de protocolo de 1920×1080.
El modo inicial es el GOP que ya existe; no se inventan modos que el huésped no
pueda presentar. Las escrituras registran páginas y rangos de bytes modificados.
La canalización existente GPU-VIRTUAL/QSSD convierte esos cambios en rectángulos
para Android. Un cambio de propietario o generación obliga a refrescar la imagen.
Un reset completo o la desactivación de la decodificación PCI de memoria libera
ownership. Un reset del motor de render no cambia por sí solo la salida.

La superficie visible ocupa memoria materializada del anfitrión, por ejemplo
3 MiB para 1024×768×4. Este cambio no sustituye la representación existente de
VRAM lógica ni implementa almacenamiento generativo por semilla de texturas.

## Perfiles Windows alternativos

Los tres perfiles corresponden al mismo PCI `1b36:c083`; Windows selecciona uno.

- `ReversePrimeDisplay`: miniport Display-Only WDDM 1.3; un monitor, modo fijo,
  copias de rectángulos sucios y movimientos desde una superficie sombra.
  Windows puede renderizar por software y presentar por C08. No incluye UMD 3D.
- `ReversePrimeRender`: conserva el puente KMD/UMD experimental, con geometría
  indexada e instanciada dentro del perfil limitado de shaders identidad y
  triángulos. Las escenas se verifican mediante readback y ticket del scheduler.
  DXGI Present sigue sin estar implementado como salida de escritorio.
- `ReversePrimeGpu`: transporte WDM privado para probar DMA y comandos del
  dispositivo. No se anuncia como WDDM.

La incorporación de `DrawIndexed`, `DrawInstanced` y `DrawIndexedInstanced` valida
buffers, índices de 16/32 bits, desplazamientos, vértice base con signo y tasas
por instancia antes de alterar el lote. El límite es 12288 vértices materializados.
Los accesos fuera del recurso se rechazan explícitamente en este perfil de
desarrollo; no se reclama conformidad completa con la lectura cero de Direct3D.
También se corrige la lectura de un render target que sólo recibió un clear.

## Diagnóstico y evidencia

`windows_pnp.gpu` busca el ID PCI exacto y distingue dispositivo ausente,
servicio sin seleccionar y lectura fallida. Publica estado, código de problema
y NTSTATUS. `guest_gpu.display` publica propietario, modo, memoria residente,
adquisiciones/liberaciones, bytes escritos al BAR y presentaciones desde VRAM.
La pantalla de telemetría Android muestra estos datos.

Las pruebas relevantes son:

1. `reverse_windows_prime_gpu_display`: PCI/MMIO reales del emulador; separación
   GOP/C08, 500 escrituras de byte comparadas con imagen completa, DMA a VRAM,
   presentaciones válidas/inválidas y devolución de ownership.
2. `reverse_windows_prime_display_blit`: imagen completa, ocho direcciones de
   solapamiento, 1200 cuadros aleatorios, padding y errores sin mutación parcial.
3. `reverse_windows_prime_vertex_assembly`: índices, strides, base vertex y
   divisores de instancias con límites y validación atómica.
4. `reverse_windows_boot_wait_probe`: lectura PnP acotada y reconocimiento exacto.
5. `reverse_windows_prime_gpu_guest` y `reverse_windows_prime_vbe_guest`:
   regresión de los caminos ya existentes.
6. `prime_render_umd_test.exe`: callbacks D3D reales del UMD sobre un transporte
   de prueba en Windows. No equivale a instalar el KMD en la VM.

La compilación Windows comprueba firmas y catálogos de los paquetes. La carga
real en el Windows de X, los cambios de energía de ese invitado y la imagen en
el teléfono requieren una ejecución posterior allí. Las herramientas de
`guest/windows/README-GPU.md` verifican servicio, error PnP y bytes instalados;
un INF sólo almacenado no se presenta como un dispositivo funcionando.

## Trabajo que queda

El siguiente hito 3D necesita ampliar shaders, constantes, texturas y samplers,
completar la ruta DXGI/presentación y la gestión de recursos/fences exigida por
Windows, y verificar la integración conjunta sobre el Adreno real. El DOD y el
Render son perfiles alternativos de esta primera entrega: no deben describirse
como una única GPU que ya renderiza y presenta todo el escritorio por hardware.
