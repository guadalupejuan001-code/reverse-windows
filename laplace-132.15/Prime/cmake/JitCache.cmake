# Ceiling, in MiB, for the metadata of all translated-block caches
# (src/c06_motherboard.hpp, govern_jit_caches). Each processor's cache grows to
# 126 MiB once warm; sixteen of them reached 2 GiB in the 2026-12-07 phone run.
# Over the ceiling, the caches of the processors that used theirs least are
# dropped and refill on demand. 0 disables the governor.
set(REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB "512" CACHE STRING
    "Ceiling for translated-block cache metadata across all vCPUs, in MiB (0 = unlimited)")
if(NOT REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB MATCHES "^[0-9]+$" OR REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB GREATER 65536)
  message(FATAL_ERROR "REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB must be an integer within 0..65536")
endif()
add_compile_definitions(REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=${REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB}ULL)
