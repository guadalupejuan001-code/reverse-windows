# Pages one processor may fill per hold of the shared bus
# (src/c06_motherboard.hpp, retire_zero_fill). Windows zeroes a large page with
# one KeZeroPages call and the fill operator stops at every 4 KiB boundary. In
# the 2026-12-07 phone run the zeroing processor took the bus 12.9 million
# times, about one page each, and waited 106 us on average for every one. Each
# page of a burst is still a complete operator call with its own guards and
# its 352 retired steps. 1 keeps one page per hold, as before.
set(REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES "64" CACHE STRING
    "4 KiB pages one processor may fill per hold of the bus (1..512; 1 = as before)")
if(NOT REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES MATCHES "^[0-9]+$" OR
   REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES LESS 1 OR REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES GREATER 512)
  message(FATAL_ERROR "REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES must be an integer within 1..512")
endif()
add_compile_definitions(REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=${REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES}U)
