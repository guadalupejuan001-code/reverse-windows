#pragma once

#include "../../src/c08_gpu_protocol.h"

// Only the driver programs bus addresses from its DMA common buffer. All
// offsets supplied by clients are relative to virtual VRAM.
#define RWGPU_IOCTL_DRAW CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA)
#define RWGPU_IOCTL_GET_DMA CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)
// Upload data is passed in DeviceIoControl's MDL buffer (lpOutBuffer).
#define RWGPU_IOCTL_UPLOAD CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_IN_DIRECT, FILE_WRITE_DATA)
#define RWGPU_IOCTL_DOWNLOAD CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_OUT_DIRECT, FILE_WRITE_DATA)
#define RWGPU_IOCTL_DRAW_VRAM CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_OUT_DIRECT, FILE_WRITE_DATA)
// Bounded staged access to the shared InfiniteCore session. No guest bus address.
#define RWGPU_IOCTL_QUANTUM CTL_CODE(FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_WRITE_DATA)
// Input is RwGpuDrawVramRequest (offset = mask byte) followed by staged vertices.
#define RWGPU_IOCTL_DRAW_ETHER_MASK CTL_CODE(FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_WRITE_DATA)
// Render to the adapter's color attachment and return its BGRA image.
#define RWGPU_IOCTL_DRAW_EFFECTS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x807, METHOD_BUFFERED, FILE_WRITE_DATA)
#define RWGPU_DEVICE_PATH L"\\\\.\\ReversePrimeGpu"

typedef struct RwGpuDrawRequest {
  uint32_t version, width, height, clear_rgba, vertex_count;
} RwGpuDrawRequest;

typedef struct RwGpuDmaInfo {
  uint64_t logical_bytes;
  uint32_t transfer_bytes, capabilities;
} RwGpuDmaInfo;

typedef struct RwGpuVramTransfer {
  uint64_t offset;
  uint32_t version, bytes;
} RwGpuVramTransfer;

typedef struct RwGpuDrawVramRequest {
  uint64_t offset;
  RwGpuDrawRequest draw;
  uint32_t reserved;
} RwGpuDrawVramRequest;


typedef struct RwGpuQuantumRequest {
  uint64_t offset, auxiliary;
  uint32_t version, operation, bytes, reserved;
} RwGpuQuantumRequest;

// The anchors follow this request. The image follows the result header.
typedef struct RwGpuEffectsRequest {
  uint32_t width, height, clear_rgba, flags;
  RwGpuEffectField field;
} RwGpuEffectsRequest;

typedef struct RwGpuEffectsResult {
  uint32_t submitted, merged;
} RwGpuEffectsResult;
