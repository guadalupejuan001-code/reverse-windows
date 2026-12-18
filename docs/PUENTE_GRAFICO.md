# Puente gráfico: juegos de Reverse Linux → GPU virtual → Adreno 730

Meta: Hogwarts Legacy (PC, DX12) corriendo en Reverse Linux dentro de la máquina, en el Galaxy S22.
Todo siempre activo, sin interruptores.

## Cadena completa

```
Juego x86 (DX9-11 / DX12 / OpenGL / Vulkan)
  → DXVK (DX9-11) · VKD3D-Proton (DX12) · Zink (OpenGL)     [Reverse Linux]
  → Vulkan → Mesa Venus (virtio_icd)                         [Reverse Linux, ya en la ISO]
  → kernel virtio_gpu (blob, hostmem, context_init)          [Reverse Linux]
  → dispositivo virtio-gpu de la máquina                     [Pieza B]
      · franjas sin cambio (FramebufferWorkAuthority) dentro de la GPU
      · cuadro repetido por Laplace (RWGPU_REG_LAPLACE_FRAME)
      · memoria de la GPU sobre QRAM/QSSD
  → virglrenderer Venus (render server)                      [Pieza A]
  → Vulkan del teléfono: Turnip (Mesa) en Adreno 730         [Pieza A]
  → pantalla 2340×1080 a 120 Hz, sin copias GPU→CPU
```

OpenGL, Vulkan y DirectX entran por un solo canal (Vulkan), así todo es compatible con todo.

## Requisitos verificados

- Guest Venus necesita del kernel virtio_gpu: `3D_FEATURES`, `CAPSET_QUERY_FIX`, `RESOURCE_BLOB`,
  `HOST_VISIBLE`, `CONTEXT_INIT` (kernel 5.16 o superior). Fuente: docs.mesa3d.org/drivers/venus.
- Host Venus en Android: Vulkan 1.1 + `VK_EXT_external_memory_dma_buf`,
  `VK_EXT_image_drm_format_modifier`, `VK_EXT_queue_family_foreign`. El driver cerrado de Qualcomm
  no garantiza dma_buf; Turnip sí. Por eso el lado teléfono carga Turnip dentro de la app.
- El dispositivo debe ofrecer blob + ventana hostmem (shared memory cap de virtio-pci); QEMU usa
  entre 256 MB y 8 GB.
- DX12 (VKD3D-Proton) necesita Vulkan 1.3: usar virglrenderer 1.1 o superior.

## Prueba hecha (2026-12-18)

virglrenderer 1.0.0 compilado con Venus; guest Venus → vtest → render server → lavapipe:
`deviceName = Virtio-GPU Venus (llvmpipe ...)`, `driverName = venus`, `apiVersion = 1.2.0`.
La cadena funciona de punta a punta; falta cambiar vtest por el dispositivo de la máquina
y lavapipe por Turnip/Adreno.

## Orden de trabajo

1. **B** – dispositivo virtio-gpu en `c06_motherboard` (mismo patrón que `GuestGpuC08`):
   virtio-pci moderno, colas de control y cursor, capset Venus, blob, hostmem, fences por MSI.
2. **A** – virglrenderer ≥1.1 + Turnip para Android arm64 en el APK; presentación Vulkan directa.
3. **C** – ISO: virtio_gpu en el kernel, Venus + Zink activos por defecto.
4. **D** – Proton + DXVK + VKD3D-Proton; medir FPS reales en el S22.

## Estado (2026-12-18)

| Pieza | Estado | Prueba |
|---|---|---|
| Memoria GPU sobre QRAM (SparseRam), derrame a QSSD | hecho | `puente_gpu_qram`: 16 GiB lógicos sobre 512 MiB reales, 0 errores |
| Memoria unificada CPU/GPU | hecho | `puente_unificada`: subida de 512 MiB sin copia |
| reverseGPU (puerta virtio-gpu, MSI-X, 2D, Venus, blobs, carriles) | hecho | `puente_reverse_gpu` |
| Conectada a la placa C06, ranura 4 | hecho | `puente_placa` |
| Ventana de la tarjeta = QRAM de la máquina (E820 + ACPI 64 bits) | hecho (mundo-X `fd795c8`) | `puente_ventana_qram` |
| Vigilante de escrituras por dispositivo | hecho (mundo-X `e675de1`) | 1 página revisada en vez de 32.768 |
| Motor Venus real (virglrenderer) | hecho en el banco (lavapipe) | `puente_motor_venus`: capset Venus, contexto, fences |
| virglrenderer + Turnip compilados para Android arm64 en el APK | pendiente | — |
| Reverse Linux: virtio_gpu + Venus + Zink + DXVK/VKD3D-Proton activos | pendiente | — |
