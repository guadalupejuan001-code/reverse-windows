#pragma once
#include "c08_gpu_protocol.h"

// Guest-physical, synchronous C08 protocol; these are not host/IOMMU DMA
// addresses. The driver owns and keeps all listed nonpaged pages alive until
// the command ticket completes. The host retains neither page nor descriptor
// pointers after completion. No change to the existing ABI is required: the
// additional command is negotiated through RWGPU_CAP_PRESENT_RAM.
#define RWGPU_PRESENT_RAM_VERSION 1u
#define RWGPU_PRESENT_RAM_DESCRIPTOR_BYTES (64u * 1024u)
#define RWGPU_PRESENT_RAM_MAX_PAGES (RWGPU_SCANOUT_BAR_BYTES / RWGPU_PAGE_BYTES + 1u)
#define RWGPU_PRESENT_RAM_MAX_RECTS 256u

typedef struct RwGpuPresentRam {
  uint32_t version, width, height, pitch;
  uint32_t surface_bytes, first_page_offset, pages, rects;
  uint32_t flags, reserved;
  // uint64_t page_addresses[pages], then RwGpuPresentRect rectangles[rects].
  // All integers are little endian. Page addresses are 4096-byte aligned.
} RwGpuPresentRam;

typedef struct RwGpuPresentRect {
  uint32_t x, y, width, height;
} RwGpuPresentRect;

static inline uint32_t rwgpu_present_ram_descriptor_bytes(uint32_t pages, uint32_t rects) {
  if (!pages || pages > RWGPU_PRESENT_RAM_MAX_PAGES || !rects || rects > RWGPU_PRESENT_RAM_MAX_RECTS)
    return 0;
  return (uint32_t)sizeof(RwGpuPresentRam) + pages * (uint32_t)sizeof(uint64_t) +
      rects * (uint32_t)sizeof(RwGpuPresentRect);
}
