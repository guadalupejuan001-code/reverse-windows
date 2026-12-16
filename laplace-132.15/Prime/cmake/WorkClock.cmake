# Guest work clock (src/c06_motherboard.hpp, limit_to_guest_work). After
# ExitBootServices one guest second costs this many retired guest steps summed
# over all vCPUs, and guest time never runs ahead of host time. 0 keeps the
# active clock on host time exactly as before. Laboratory default; not yet
# validated with a Windows boot.
set(REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND "32000000" CACHE STRING
    "Guest steps per guest second after ExitBootServices (0 = host time; else 3579545..1000000000)")
if(NOT REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND MATCHES "^[0-9]+$")
  message(FATAL_ERROR "REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND must be a non-negative integer")
endif()
if(NOT REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND EQUAL 0 AND
   (REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND LESS 3579545 OR
    REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND GREATER 1000000000))
  message(FATAL_ERROR "REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND must be 0 or within 3579545..1000000000")
endif()
add_compile_definitions(
  REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=${REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND}ULL)
# Steps of one processor turn while the work clock runs (src/c06_motherboard.hpp,
# turn_steps). A turn can delay a timer edge of another processor by this many
# steps of guest time: 512 steps are 16 us at 32000000 steps per second.
set(REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS "512" CACHE STRING
    "Steps of one processor turn while the work clock runs (32..4096)")
if(NOT REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS MATCHES "^[0-9]+$" OR
   REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS LESS 32 OR REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS GREATER 4096)
  message(FATAL_ERROR "REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS must be an integer within 32..4096")
endif()
add_compile_definitions(REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=${REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS}U)
