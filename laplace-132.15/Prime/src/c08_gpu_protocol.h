#pragma once
#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

// Little-endian PCI command ABI shared by the guest package and the VM.
// Only a full doorbell write with the next ticket commits a command.
#define RWGPU_VENDOR_ID 0x1B36u
#define RWGPU_DEVICE_ID 0xC083u
#define RWGPU_BAR_BYTES 0x80000u
#define RWGPU_BAR_DEFAULT 0xE1800000u
#define RWGPU_BAR_WINDOW_BYTES 0x02000000u
#define RWGPU_SCANOUT_BAR_BYTES 0x01000000u
#define RWGPU_SCANOUT_BAR_DEFAULT 0xE0000000u
#define RWGPU_PCI_SCANOUT_BAR 0x10u
#define RWGPU_PCI_CONTROL_BAR 0x14u
#define RWGPU_STAGE_OFFSET 0x1000u
#define RWGPU_STAGE_BYTES (256u * 1024u)
// The quantum plane aliases the CPU Ether aperture for its first 256 bytes.
#define RWGPU_QUANTUM_TRANSFER_BYTES 256u
// One block is one atomic Clifford circuit on the shared CPU/VRAM state.
#define RWGPU_QUANTUM_MAX_GATES 64u
typedef struct RwGpuQuantumGate {
  uint32_t opcode, reserved;
  uint64_t first, second; // Bit offsets within the quantum VRAM plane.
} RwGpuQuantumGate;
enum RwGpuGateOpcode {
  RWGPU_GATE_H = 'H', RWGPU_GATE_S = 'S', RWGPU_GATE_X = 'X', RWGPU_GATE_Y = 'Y',
  RWGPU_GATE_Z = 'Z', RWGPU_GATE_CX = 'C', RWGPU_GATE_CZ = 'D'
};
#define RWGPU_PAGE_BYTES 4096u
#define RWGPU_VRAM_BATCH_BYTES (15u * RWGPU_PAGE_BYTES)
#define RWGPU_DIRECT_TRANSFER_BYTES (2048u * RWGPU_PAGE_BYTES)
#define RWGPU_LOGICAL_BYTES UINT64_C(120000000000)
#define RWGPU_MAGIC 0x55504752u
#define RWGPU_ABI 1u
#define RWGPU_MAX_VERTICES 12288u
#define RWGPU_MAX_WIDTH 1920u
#define RWGPU_MAX_HEIGHT 1080u
#define RWGPU_EFFECTS_ABI 1u
#define RWGPU_EFFECTS_MAX_ANCHORS 4096u

enum RwGpuRegister {
  RWGPU_REG_MAGIC = 0x00, RWGPU_REG_ABI = 0x04,
  RWGPU_REG_LOGICAL_LO = 0x08, RWGPU_REG_LOGICAL_HI = 0x0c,
  RWGPU_REG_CAPS = 0x10, RWGPU_REG_STATUS = 0x14,
  RWGPU_REG_OFFSET_LO = 0x18, RWGPU_REG_OFFSET_HI = 0x1c,
  RWGPU_REG_LENGTH = 0x20, RWGPU_REG_WIDTH = 0x24, RWGPU_REG_HEIGHT = 0x28,
  RWGPU_REG_CLEAR_RGBA = 0x2c, RWGPU_REG_TICKET = 0x30,
  RWGPU_REG_DOORBELL = 0x34, RWGPU_REG_COMPLETED = 0x38,
  RWGPU_REG_FORMAT = 0x3c, RWGPU_REG_MODE_WIDTH = 0x40, RWGPU_REG_MODE_HEIGHT = 0x44,
  RWGPU_REG_VRAM_BATCH_BYTES = 0x48,
  RWGPU_REG_AUX_LO = 0x4c, RWGPU_REG_AUX_HI = 0x50,
  RWGPU_REG_LENGTH_HI = 0x54, RWGPU_REG_RESULT_LO = 0x58, RWGPU_REG_RESULT_HI = 0x5c,
  RWGPU_REG_DIRECT_MAX = 0x60, RWGPU_REG_BUS_MASTER = 0x64,
  RWGPU_REG_FENCE_LAST = 0x68, RWGPU_REG_IRQ_STATUS = 0x6c,
  RWGPU_REG_IRQ_ACK = 0x70, RWGPU_REG_FENCE_PREEMPT = 0x74,
  RWGPU_REG_FENCE_FAULT = 0x78, RWGPU_REG_SCHEDULED_DRAW_TICKET = 0x7c,
  RWGPU_REG_PREEMPT_LAST = 0x80, RWGPU_REG_ENGINE_RESET = 0x84,
  RWGPU_REG_QUANTUM_MAX = 0x88, RWGPU_REG_QUANTUM_BASE_LO = 0x8c,
  RWGPU_REG_QUANTUM_BASE_HI = 0x90, RWGPU_REG_QUANTUM_MAX_GATES = 0x94,
  RWGPU_REG_MODE_PITCH = 0x98, RWGPU_REG_SCANOUT_FORMAT = 0x9c,
  RWGPU_REG_DISPLAY_OWNED = 0xa0,
  // A single 32-bit write carries the next ticket and requests DRAW_READBACK.
  // Same state, validation, DMA and completion as the standard two writes.
  RWGPU_REG_LAPLACE_FRAME = 0xa4
};
// UPLOAD, DOWNLOAD and COPY use OFFSET as source and AUX as destination.
// RAM addresses are physical and require PCI bus mastering. VRAM addresses
// are logical. LENGTH_HI extends LENGTH for these commands and SUM_INDICES.
enum RwGpuCommand {
  RWGPU_WRITE = 1, RWGPU_READ = 2, RWGPU_DRAW = 3, RWGPU_READ_COLOR = 4,
  RWGPU_UPLOAD = 5, RWGPU_DOWNLOAD = 6, RWGPU_COPY = 7, RWGPU_SUM_INDICES = 8,
  RWGPU_DRAW_VRAM = 9, RWGPU_READ_COLOR_RAM = 10, RWGPU_DRAW_RAM = 11,
  // OFFSET points at vertices and AUX at the BGRA output in guest RAM.
  // One ticket completes the draw and the entire readback.
  RWGPU_DRAW_READBACK = 12,
  // OFFSET is the physical DMA buffer, LENGTH is its size and AUX the
  // scheduler's fence. PREEMPT uses AUX for the preemption fence.
  RWGPU_SUBMIT_DMA = 13, RWGPU_PREEMPT = 14,
  // STORE/LOAD transfer staged basis bytes at OFFSET. SAVE/RESTORE transfer
  // between the shared quantum plane and persistent qSSD VRAM at that offset.
  RWGPU_QUANTUM_STORE = 15, RWGPU_QUANTUM_LOAD = 16,
  RWGPU_QUANTUM_SAVE = 17, RWGPU_QUANTUM_RESTORE = 18,
  // H uses OFFSET as a bit index. CX uses OFFSET (control) and AUX (target).
  // Both gates require LENGTH=0. Basis reads never implicitly measure a qubit.
  RWGPU_QUANTUM_H = 19, RWGPU_QUANTUM_CX = 20,
  // Explicit whole-session snapshot, including qubits outside the VRAM. All parameters zero.
  RWGPU_QUANTUM_CHECKPOINT_STATE = 21, RWGPU_QUANTUM_RESTORE_STATE = 22,
  // Staged triangles, OFFSET = shared Ether mask byte offset, AUX = draw flags.
  // Bit i (LSB first) enables triangle i. All mask bytes must have a definite basis value.
  RWGPU_DRAW_ETHER_MASK = 23,
  // Staged RwGpuQuantumGate records, LENGTH in bytes, OFFSET and AUX zero.
  RWGPU_QUANTUM_BLOCK = 24,
  // Staged RwGpuEffectField followed by anchors. OFFSET is flags, AUX is zero.
  // RESULT_LO reports submitted splats and RESULT_HI reports merged anchors.
  RWGPU_DRAW_EFFECTS = 25,
  // Fixed-mode independent scanout. ACQUIRE snapshots GOP pixels into C08;
  // RELEASE returns the host monitor to GOP. OFFSET/AUX/LENGTH must be zero.
  RWGPU_DISPLAY_ACQUIRE = 26, RWGPU_DISPLAY_RELEASE = 27,
  // Copy tightly packed BGRA/BGRX from logical VRAM to the owned display.
  // OFFSET is VRAM, LENGTH is width*height*4, WIDTH/HEIGHT match the mode;
  // AUX must be zero. Completion means the pixels are ready for host capture.
  RWGPU_PRESENT_VRAM = 28,
  // OFFSET is the guest-physical address of a snapshotted RwGpuPresentRam
  // descriptor (see c08_present_dma.h), LENGTH its bytes, AUX must be zero.
  // Completion is synchronous: all source bytes are consumed before ticket.
  RWGPU_PRESENT_RAM = 29
};
enum RwGpuStatus { RWGPU_IDLE = 0, RWGPU_OK = 1, RWGPU_BAD_COMMAND = 2,
                  RWGPU_INVALID = 3, RWGPU_UNAVAILABLE = 4, RWGPU_FAILED = 5,
                  RWGPU_QUANTUM_UNAVAILABLE = 6, RWGPU_NO_CHECKPOINT = 7, RWGPU_CORRUPT_CHECKPOINT = 8 };
enum RwGpuCaps {
  RWGPU_CAP_VRAM = 1, RWGPU_CAP_TRIANGLES = 2, RWGPU_CAP_DIRECT_VRAM = 4,
  RWGPU_CAP_SUM_INDICES = 8, RWGPU_CAP_DRAW_VRAM = 16, RWGPU_CAP_COLOR_DMA = 32,
  RWGPU_CAP_DRAW_RAM = 64, RWGPU_CAP_COLOR_ALPHA = 128, RWGPU_CAP_DRAW_READBACK = 256,
  RWGPU_CAP_WDDM_SCHEDULER = 512, RWGPU_CAP_QUANTUM_VRAM = 1024, RWGPU_CAP_QUANTUM_STATE = 2048,
  RWGPU_CAP_ETHER_MASK = 4096, RWGPU_CAP_QUANTUM_BLOCK = 8192, RWGPU_CAP_EFFECTS = 16384,
  RWGPU_CAP_SCANOUT = 32768, RWGPU_CAP_PRESENT_RAM = 65536, RWGPU_CAP_LAPLACE_FRAME = 131072
};
enum RwGpuScanoutFormat { RWGPU_SCANOUT_BGRX8888 = 1 };
enum RwGpuIrq { RWGPU_IRQ_COMPLETE = 1, RWGPU_IRQ_PREEMPT = 2, RWGPU_IRQ_FAULT = 4 };
#define RWGPU_PCI_MSI_CAP 0x50u
// DRAW uses OFFSET as flags. DRAW_VRAM and DRAW_RAM use OFFSET as the source
// in VRAM or guest physical RAM and AUX as flags. READ_COLOR and READ_COLOR_RAM
// address the last tightly packed, top-down draw. READ_COLOR_RAM uses AUX for
// the physical RAM target.
#define RWGPU_DRAW_PRESENT_VBE UINT64_C(1)
// Offscreen output with real alpha, in BGRA order. VBE remains BGRX.
#define RWGPU_DRAW_COLOR_ALPHA UINT64_C(2)
// RWGPU_DRAW_EFFECTS also accepts RWGPU_DRAW_PRESENT_VBE. The exact path
// projects all anchors without adaptive merging for image comparison.
#define RWGPU_EFFECTS_EXACT UINT64_C(2)

typedef struct RwGpuEffectField {
  uint32_t version, anchor_count;
  uint64_t logical_population;
  float clip_from_world[16]; // Column-major, OpenGL clip depth [-w,w].
} RwGpuEffectField;

typedef struct RwGpuEffectAnchor {
  uint64_t represented; // Length of this anchor's contiguous logical span.
  float x, y, z, extent; // XLab effect position and max of its two extents.
  uint32_t rgba, reserved;
} RwGpuEffectAnchor;

// Colors are RGBA8 from the least to the most significant byte.
typedef struct RwGpuVertex {
  float x, y, z, w;
  uint32_t rgba;
} RwGpuVertex;
