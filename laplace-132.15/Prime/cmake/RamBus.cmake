# Select one virtual transport width for every translation unit, including
# QuantumRam. The default remains the current 32-byte / 256-bit path.
include("${CMAKE_CURRENT_LIST_DIR}/Throughput.cmake")
set(REVERSE_WINDOWS_RAM_BUS_BITS "256" CACHE STRING "RAM transport width: 64, 128, 256 or 512")
set_property(CACHE REVERSE_WINDOWS_RAM_BUS_BITS PROPERTY STRINGS 64 128 256 512)
if(NOT REVERSE_WINDOWS_RAM_BUS_BITS MATCHES "^(64|128|256|512)$")
  message(FATAL_ERROR "REVERSE_WINDOWS_RAM_BUS_BITS must be 64, 128, 256 or 512")
endif()

# Compile the optional VRAM transport only for explicit experiments. A runtime
# OFF branch alone had measurable cost on tiny resident reads; production keeps
# the original memcpy expression and object layout.
option(REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
       "Compile the optional 512-bit GpuVram payload transport" OFF)
if(REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512)
  add_compile_definitions(REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)
endif()
add_compile_definitions(MUNDO_X_RAM_BUS_BITS=${REVERSE_WINDOWS_RAM_BUS_BITS})

# Keep the read-path and transport experiments independent. The unified probe
# changes page resolution, not guest operand width or the QRAM representation.
option(REVERSE_WINDOWS_ETHER_UNIFIED_READ_PROBE
       "Resolve compact JIT reads and optional resident views in one page lookup" ON)
option(REVERSE_WINDOWS_RAM_BUS512_REFINEMENT
       "Use exact bounded snapshots and vector tails for the 512-bit RAM transport" ON)
option(REVERSE_WINDOWS_RAM_BUS512_BULK
       "Experiment with an explicit 512-bit bulk RAM mover" OFF)
option(REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT
       "Use exact bounded snapshots for the optional 512-bit VRAM transport" ON)
option(REVERSE_WINDOWS_VRAM_BUS512_BULK
       "Experiment with an explicit 512-bit bulk VRAM mover" OFF)
add_compile_definitions(
  MUNDO_X_ETHER_UNIFIED_READ_PROBE=$<BOOL:${REVERSE_WINDOWS_ETHER_UNIFIED_READ_PROBE}>
  MUNDO_X_RAM_BUS512_REFINEMENT=$<BOOL:${REVERSE_WINDOWS_RAM_BUS512_REFINEMENT}>
  MUNDO_X_RAM_BUS512_BULK=$<BOOL:${REVERSE_WINDOWS_RAM_BUS512_BULK}>
  REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=$<BOOL:${REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT}>
  REVERSE_WINDOWS_VRAM_BUS512_BULK=$<BOOL:${REVERSE_WINDOWS_VRAM_BUS512_BULK}>)

# Keep one definition across the emulator and its private QuantumRam provider.
# Keep the direct rule reader selected by the complete-path ARM64 comparison.
# The span walker remains an independently measurable option, including512.
option(REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS
       "Enable one-pass generated QRAM reads up to the validated page bound" OFF)
if(REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS)
  add_compile_definitions(MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1)
else()
  add_compile_definitions(MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0)
endif()
