# These switches alter actual payload work. They are independent of the
# advertised PCIe link and of the size of a guest scalar operand. Keep one
# definition across Prime, PcMachine and the private QuantumRam provider.
option(REVERSE_WINDOWS_ETHER_BULK_RULE_READ
       "Generate bounded QRAM rule payloads in complete batches" ON)
option(REVERSE_WINDOWS_ETHER_DENSE_WRITE_REUSE
       "Reuse uniquely owned dense pages after transactional preflight" ON)
option(REVERSE_WINDOWS_QSSD_READ_EXTENTS
       "Resolve immutable QSSD read extents once per request" ON)
option(REVERSE_WINDOWS_QSSD_REPEAT_HASH
       "Experiment with verified repeated-page hash and encoding reuse" OFF)
option(REVERSE_WINDOWS_QSSD_DIGEST8
       "Process eight independent QSSD integrity streams with exact tails" ON)
option(REVERSE_WINDOWS_NVME_PRP_SCRATCH
       "Avoid clearing unused PRP scratch in commands without a PRP list" ON)
option(REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY
       "Experiment with contiguous resident VRAM cache copies" OFF)
option(REVERSE_WINDOWS_GPU_RESIDENT_PRESENT
       "Present resident VRAM without an intermediate surface copy" ON)
option(REVERSE_WINDOWS_GPU_READ_VIEW
       "Fill a bounded VRAM cache view directly before synchronous DMA" ON)
option(REVERSE_WINDOWS_GPU_WRITE_VIEW
       "Snapshot guest uploads directly into a bounded VRAM cache view" ON)
add_compile_definitions(
  MUNDO_X_ETHER_BULK_RULE_READ=$<BOOL:${REVERSE_WINDOWS_ETHER_BULK_RULE_READ}>
  MUNDO_X_ETHER_DENSE_WRITE_REUSE=$<BOOL:${REVERSE_WINDOWS_ETHER_DENSE_WRITE_REUSE}>
  REVERSE_WINDOWS_QSSD_READ_EXTENTS=$<BOOL:${REVERSE_WINDOWS_QSSD_READ_EXTENTS}>
  REVERSE_WINDOWS_QSSD_REPEAT_HASH=$<BOOL:${REVERSE_WINDOWS_QSSD_REPEAT_HASH}>
  REVERSE_WINDOWS_QSSD_DIGEST8=$<BOOL:${REVERSE_WINDOWS_QSSD_DIGEST8}>
  REVERSE_WINDOWS_NVME_PRP_SCRATCH=$<BOOL:${REVERSE_WINDOWS_NVME_PRP_SCRATCH}>
  REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY=$<BOOL:${REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY}>
  REVERSE_WINDOWS_GPU_RESIDENT_PRESENT=$<BOOL:${REVERSE_WINDOWS_GPU_RESIDENT_PRESENT}>
  REVERSE_WINDOWS_GPU_READ_VIEW=$<BOOL:${REVERSE_WINDOWS_GPU_READ_VIEW}>
  REVERSE_WINDOWS_GPU_WRITE_VIEW=$<BOOL:${REVERSE_WINDOWS_GPU_WRITE_VIEW}>)
