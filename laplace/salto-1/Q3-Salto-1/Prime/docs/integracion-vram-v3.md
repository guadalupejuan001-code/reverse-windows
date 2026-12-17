# Integración de la entrega VRAM (Codex, vram3) sobre Laplace 3

## Procedencia

- Paquete `MundoX-VRAM-parches-APK-y-driver.zip`: los 893 archivos coinciden con su `SHA256SUMS`.
- `vram/patches/prime.patch` aplicado sobre Prime `186bdb5` reproduce exactamente el árbol
  `8989ec45e64c52d89c3aba9ceb7b3848754e4c88` y, con los metadatos del manifiesto, el commit
  `24fb55be6372b58f9aa3c2663e1142b48f2bcaab` ("Optimize VRAM DMA snapshots and validate display
  driver integration"). Mundo X, GPU-VIRTUAL, Virtual-qSSD- y REVERSE-PC no cambian en esa entrega.
- Ese commit se aplicó con `cherry-pick -x` sobre Laplace 3 (`998fc2f`) sin conflictos: ningún archivo
  coincide con los cambiados por Laplace 1–3 desde `186bdb5`.

## Qué trae

- C08: DOWNLOAD y la paginación WDDM llenan una ventana acotada de la caché VRAM directamente desde el QSSD y
  la entregan al DMA de RAM; UPLOAD y la paginación toman la instantánea de RAM directamente en esa ventana,
  con la transacción QSSD y su fsync antes de publicar etiquetas. Los casos no aptos usan la ruta anterior.
  Contadores: `vram_read_view_bytes`, `vram_write_view_bytes`, `resident_download_bytes`.
- QSSD: las comprobaciones FNV-1a de integridad procesan ocho registros a la vez (antes cuatro). Cada registro
  conserva exactamente el mismo valor FNV-1a, así que el formato en disco y los discos existentes no cambian.
- Miniport Display: comprobaciones de tamaño del descriptor DMA, reintento de la presentación DMA al recuperar la
  propiedad del dispositivo y `build.ps1 -ValidateDisplayVariants`, que compila y comprueba las variantes BAR y DMA.

## Revisión

- Ventanas de lectura y escritura: no se publica ninguna etiqueta antes de verificar o confirmar los bytes; un fallo
  de lectura, integridad o escritura deja las ranuras invalidadas y el respaldo intacto. Un origen o destino que
  apunta dentro de la propia caché se copia a parte o invalida solo las páginas lógicas afectadas.
- El DMA de la vista no puede caer sobre MMIO: `direct_transfer` valida los rangos antes del helper lento.

## Comprobado aquí

- x86: `vram_transport_contract` (3603 comprobaciones), `gpu_pcie_dma` (137), `gpu_vram_transport_contract`,
  `prime_gpu_dma_present`, `storage_throughput_contract` y `qssd_seed_storage` pasan sobre Laplace 3 + VRAM.
- El benchmark `vram_transport_benchmark --suite c08 --smoke`, 40 rondas intercaladas con la vista de lectura
  activada y desactivada en x86: las lecturas frías de 1 B a 1 MiB tardan entre 2,6 % más (1 B) y 21,8 % menos
  (4 KiB, desplazamiento 7). La pérdida de 31–60 % del caso frío de 63 B que la entrega midió en Neoverse no se
  reproduce en x86; se mide de nuevo en el ARM64 de la CI.

## Pendiente

- Ejecutar el paquete Display DMA dentro del Windows invitado C08 (requiere un Windows ya instalado).
- Medir en el teléfono, con la escena o carga que usemos, tiempos de cuadro y bytes útiles.
