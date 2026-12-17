cmake_minimum_required(VERSION 3.20)
project(reverse_windows LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(cmake/RamBus.cmake)
include(cmake/CiCrypto.cmake)
include(cmake/WorkClock.cmake)
include(cmake/JitCache.cmake)
include(cmake/ZeroFill.cmake)
set(REVERSE_MUNDO_X_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/deps/mundo-X" CACHE PATH "Exact pinned mundo-X checkout containing PcMachine")
set(REVERSE_QSSD_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/deps/Virtual-qSSD-" CACHE PATH "Exact pinned Virtual-qSSD- checkout containing StateBus")
set(REVERSE_GPU_VIRTUAL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/deps/GPU-VIRTUAL" CACHE PATH "Exact pinned GPU-VIRTUAL checkout containing PhysicalWorkAuthority")
set(REVERSE_REGRAPHICS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/deps/REVERSE-PC" CACHE PATH "Exact pinned REgraphics checkout")
if(NOT EXISTS "${REVERSE_QSSD_ROOT}/include/qssd/state_bus.hpp")
  message(FATAL_ERROR "Pinned qSSD StateBus required for REVERSE Quantum Disk")
endif()
if(NOT EXISTS "${REVERSE_GPU_VIRTUAL_ROOT}/include/trabajo_fisico.hpp")
  message(FATAL_ERROR "Pinned GPU-VIRTUAL work authority required for real guest VGA delta")
endif()
if(NOT EXISTS "${REVERSE_MUNDO_X_ROOT}/pc-android/native/pc_machine.hpp")
  message(FATAL_ERROR "Missing real Mundo X PcMachine; no fake or fallback CPU is permitted")
endif()

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
include(cmake/VerifyMundoX.cmake)
reverse_windows_pin_mundo_x("${CMAKE_CURRENT_SOURCE_DIR}/config/dependencies.lock.json" "${REVERSE_MUNDO_X_ROOT}")
include(cmake/QuantumRam.cmake)
reverse_windows_add_quantum_ram("${CMAKE_CURRENT_SOURCE_DIR}")
add_library(reverse_windows_component_headers INTERFACE)
add_dependencies(reverse_windows_component_headers reverse_windows_verify_mundo_x)
target_compile_definitions(reverse_windows_component_headers INTERFACE
  MUNDO_X_PC_STATE_RAM=1
  REVERSE_MUNDO_X_SOURCE_SHA="${REVERSE_MUNDO_X_SOURCE_SHA}")
target_include_directories(reverse_windows_component_headers INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${REVERSE_MUNDO_X_ROOT}/pc-android/native"
  "${REVERSE_MUNDO_X_ROOT}/native/include"
  "${REVERSE_QSSD_ROOT}/include"
  "${REVERSE_GPU_VIRTUAL_ROOT}/include")
target_link_libraries(reverse_windows_component_headers INTERFACE
  Threads::Threads ZLIB::ZLIB reverse_windows_quantum_ram)
include(cmake/PlatformSecurity.cmake)
reverse_windows_link_platform_security(reverse_windows_component_headers INTERFACE)
if(PRIME_OPENSSL_ROOT)
  add_executable(reverse_windows_verify_secure_boot src/verify_secure_boot.cpp)
  target_link_libraries(reverse_windows_verify_secure_boot PRIVATE reverse_windows_component_headers)
endif()
if(PRIME_OPENSSL_ROOT AND PRIME_LIBTPMS_ROOT)
  add_executable(reverse_windows_iso_trace src/windows_iso_boot_trace.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_iso_trace PRIVATE MUNDO_X_PC_ETHER_NEXT=1
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  target_link_libraries(reverse_windows_iso_trace PRIVATE reverse_windows_component_headers)
endif()
option(REVERSE_WINDOWS_GLES_GUEST "Compile the REgraphics EGL/GLES2 guest renderer" ON)
if(REVERSE_WINDOWS_GLES_GUEST)
  find_path(REVERSE_EGL_INCLUDE EGL/egl.h)
  find_path(REVERSE_GLES_INCLUDE GLES2/gl2.h)
  find_library(REVERSE_EGL_LIBRARY EGL)
  find_library(REVERSE_GLES_LIBRARY GLESv2)
  if(REVERSE_EGL_INCLUDE AND REVERSE_GLES_INCLUDE AND REVERSE_EGL_LIBRARY AND REVERSE_GLES_LIBRARY)
    if(NOT EXISTS "${REVERSE_REGRAPHICS_ROOT}/src/regraphics/guest_renderer.hpp")
      message(FATAL_ERROR "Pin REVERSE-PC's REgraphics guest draw backend or disable the GLES guest path explicitly")
    endif()
    target_include_directories(reverse_windows_component_headers INTERFACE
      "${REVERSE_REGRAPHICS_ROOT}/src" "${REVERSE_EGL_INCLUDE}" "${REVERSE_GLES_INCLUDE}")
    target_compile_definitions(reverse_windows_component_headers INTERFACE REVERSE_WINDOWS_GLES_GUEST=1)
    target_link_libraries(reverse_windows_component_headers INTERFACE "${REVERSE_EGL_LIBRARY}" "${REVERSE_GLES_LIBRARY}")
  else()
    message(STATUS "EGL/GLES2 development libraries missing; native VBE remains available")
  endif()
endif()
if(MSVC)
  target_compile_options(reverse_windows_component_headers INTERFACE /fp:strict)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(reverse_windows_component_headers INTERFACE -frounding-math)
endif()

add_executable(reverse_windows_boot_probe src/reverse_windows_boot_probe.cpp
  "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
  "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
target_compile_definitions(reverse_windows_boot_probe PRIVATE MUNDO_X_PC_ETHER_NEXT=1)
target_link_libraries(reverse_windows_boot_probe PRIVATE reverse_windows_component_headers)

# ISO-free hardware readiness audit: one canonical PcMachine, Ether/XI,
# one QSSD BlockDisk, PCI ATA, GPU-VIRTUAL planner, qSSD GraphicsWorkState.
add_executable(reverse_windows_c09r_hardware_preflight src/c09r_hardware_preflight.cpp)
target_link_libraries(reverse_windows_c09r_hardware_preflight PRIVATE reverse_windows_component_headers)
if(MSVC)
  target_compile_options(reverse_windows_boot_probe PRIVATE /W4)
else()
  target_compile_options(reverse_windows_boot_probe PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  include(cmake/BusReadTests.cmake)
  include(cmake/AlphaReadFixTests.cmake)
  include(cmake/ThroughputTests.cmake)
  foreach(gpu_test IN ITEMS prime_vertex_assembly prime_display_blit)
    add_executable(reverse_windows_${gpu_test}_test tests/${gpu_test}_test.cpp)
    add_test(NAME reverse_windows_${gpu_test} COMMAND reverse_windows_${gpu_test}_test)
  endforeach()
  add_executable(reverse_windows_prime_gpu_display_test tests/prime_gpu_display_test.cpp)
  target_link_libraries(reverse_windows_prime_gpu_display_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_prime_gpu_display COMMAND reverse_windows_prime_gpu_display_test)
  set_tests_properties(reverse_windows_prime_gpu_display PROPERTIES TIMEOUT 60
    ENVIRONMENT "EGL_PLATFORM=surfaceless;LIBGL_ALWAYS_SOFTWARE=1")
  # Runtime refinement contracts. Metadata runs on Linux x86_64/AArch64; guest
  # execution and ABI safety must also run on an actual AArch64 host in CI.
  foreach(runtime_test IN ITEMS ether_jit_cache_lazy ether_jit_cache_lazy_guest
                                mulx_adx_cache qram_qssd_seed_dma laplace_crypto_probe laplace_wide_arithmetic laplace_family_diagnostic laplace_rsa_dispatch laplace_ci_pieces)
    add_executable(reverse_windows_${runtime_test}_test tests/${runtime_test}_test.cpp)
    target_link_libraries(reverse_windows_${runtime_test}_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_${runtime_test} COMMAND reverse_windows_${runtime_test}_test)
    set_tests_properties(reverse_windows_${runtime_test} PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
  endforeach()
  foreach(runtime_bench IN ITEMS ether_jit_cache_layout qram_qssd_seed_dma)
    add_executable(reverse_windows_${runtime_bench}_bench tests/${runtime_bench}_bench.cpp)
    target_link_libraries(reverse_windows_${runtime_bench}_bench PRIVATE reverse_windows_component_headers)
  endforeach()
  add_executable(reverse_windows_iso_reference_cache_test tests/iso_reference_cache_test.cpp)
  target_link_libraries(reverse_windows_iso_reference_cache_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_iso_reference_cache COMMAND reverse_windows_iso_reference_cache_test)
  add_executable(reverse_windows_iso_reference_session_test tests/iso_reference_session_test.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_iso_reference_session_test PRIVATE
    MUNDO_X_PC_ETHER_NEXT=1 REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  target_link_libraries(reverse_windows_iso_reference_session_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_iso_reference_fixture
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/iso_reference_session_fixture.py"
      "${CMAKE_CURRENT_BINARY_DIR}/reference-fixture.iso")
  set_tests_properties(reverse_windows_iso_reference_fixture PROPERTIES FIXTURES_SETUP iso_reference)
  add_test(NAME reverse_windows_iso_reference_session COMMAND reverse_windows_iso_reference_session_test
    "${CMAKE_CURRENT_BINARY_DIR}/reference-fixture.iso" "${CMAKE_CURRENT_BINARY_DIR}/reference-session")
  set_tests_properties(reverse_windows_iso_reference_session PROPERTIES FIXTURES_REQUIRED iso_reference)
  add_executable(reverse_windows_diagnostic_snapshot_test tests/diagnostic_snapshot_test.cpp)
  target_include_directories(reverse_windows_diagnostic_snapshot_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(reverse_windows_diagnostic_snapshot_test PRIVATE Threads::Threads)
  add_test(NAME reverse_windows_diagnostic_snapshot COMMAND reverse_windows_diagnostic_snapshot_test)
  add_executable(reverse_windows_kd_nt_inspect_test tests/kd_nt_inspect_test.cpp)
  target_link_libraries(reverse_windows_kd_nt_inspect_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_kd_nt_inspect COMMAND reverse_windows_kd_nt_inspect_test)
  add_executable(reverse_windows_kd_debug_test tests/kd_debug_test.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_kd_debug_test PRIVATE
    MUNDO_X_PC_ETHER_NEXT=1 REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  target_link_libraries(reverse_windows_kd_debug_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_kd_debug COMMAND reverse_windows_kd_debug_test "${CMAKE_CURRENT_BINARY_DIR}/kd-snapshot-test.json")
  add_executable(reverse_windows_diagnostic_session_snapshot_test
    tests/diagnostic_session_snapshot_test.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_diagnostic_session_snapshot_test PRIVATE
    MUNDO_X_PC_ETHER_NEXT=1 REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  target_link_libraries(reverse_windows_diagnostic_session_snapshot_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_diagnostic_session_snapshot
    COMMAND reverse_windows_diagnostic_session_snapshot_test --reports
      "${CMAKE_CURRENT_BINARY_DIR}/diagnostic-session-snapshot-reports")
  set_tests_properties(reverse_windows_diagnostic_snapshot reverse_windows_diagnostic_session_snapshot
    PROPERTIES TIMEOUT 120)
  add_executable(reverse_windows_boot_storage_trace_test tests/prime_boot_storage_trace_test.cpp)
  target_link_libraries(reverse_windows_boot_storage_trace_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_boot_storage_trace COMMAND reverse_windows_boot_storage_trace_test)
  add_executable(reverse_windows_qram_lab_test
    qram-lab/tests/qram_prime_test.cpp qram-lab/src/qram_prime_window.cpp qram-lab/src/qram_prime_probe.cpp)
  target_include_directories(reverse_windows_qram_lab_test PRIVATE qram-lab/src)
  target_link_libraries(reverse_windows_qram_lab_test PRIVATE reverse_windows_component_headers)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(reverse_windows_qram_lab_test PRIVATE -ffp-contract=off)
  endif()
  add_test(NAME reverse_windows_qram_lab COMMAND reverse_windows_qram_lab_test)
  add_test(NAME reverse_windows_qram_firmware
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/qram-lab/tests/qram_firmware_test.py"
      "$<TARGET_FILE:reverse_windows_boot_probe>")
  foreach(ram_test IN ITEMS quantum_ram_authority ether_state_ram_integration)
    add_executable(reverse_windows_${ram_test}_test tests/${ram_test}_test.cpp)
    target_link_libraries(reverse_windows_${ram_test}_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_${ram_test} COMMAND reverse_windows_${ram_test}_test)
    set_tests_properties(reverse_windows_${ram_test} PROPERTIES TIMEOUT 120)
  endforeach()
  # Current-version comparison binaries use the same memory selection and
  # isolated vector provider as the APK. Historical baselines stay separate.
  foreach(bench IN ITEMS prime_execution boot_segment vram_partial)
    add_executable(reverse_windows_${bench}_bench tests/${bench}_bench.cpp)
    target_link_libraries(reverse_windows_${bench}_bench PRIVATE reverse_windows_component_headers)
  endforeach()
  add_executable(reverse_windows_pc_group6_iso_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/pc_group6_iso_test.cpp")
  target_link_libraries(reverse_windows_pc_group6_iso_test PRIVATE reverse_windows_component_headers)
  find_package(Java 11 QUIET COMPONENTS Development)
  if(Java_FOUND)
    set(riso_classes "${CMAKE_CURRENT_BINARY_DIR}/riso-host")
    set(riso_iso "${riso_classes}/interop.iso")
    set(riso_archive "${riso_classes}/interop.riso")
    set(riso_codec "${CMAKE_CURRENT_SOURCE_DIR}/iso-lab-android/app/src/main/java/com/reversewindows/isolab/IsoArchive.java")
    set(riso_host_test "${CMAKE_CURRENT_SOURCE_DIR}/iso-lab-android/host-tests/com/reversewindows/isolab/IsoArchiveTest.java")
    set(riso_fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/RisoInteropFixture.java")
    add_custom_command(OUTPUT "${riso_iso}" "${riso_archive}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${riso_classes}"
      COMMAND "${Java_JAVAC_EXECUTABLE}" -encoding UTF-8 -d "${riso_classes}"
        "${riso_codec}" "${riso_host_test}" "${riso_fixture}"
      COMMAND "${Java_JAVA_EXECUTABLE}" -cp "${riso_classes}"
        com.reversewindows.isolab.RisoInteropFixture "${riso_iso}" "${riso_archive}"
      DEPENDS "${riso_codec}" "${riso_host_test}" "${riso_fixture}"
      VERBATIM)
    add_custom_target(reverse_windows_riso_fixture DEPENDS "${riso_iso}" "${riso_archive}")
    add_executable(reverse_windows_riso_native_test tests/riso_native_test.cpp)
    add_dependencies(reverse_windows_riso_native_test reverse_windows_riso_fixture)
    target_link_libraries(reverse_windows_riso_native_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_riso_codec COMMAND "${Java_JAVA_EXECUTABLE}" -Xmx256m
      -cp "${riso_classes}" com.reversewindows.isolab.IsoArchiveTest)
    add_test(NAME reverse_windows_riso_real_iso_boot
      COMMAND reverse_windows_riso_native_test "${riso_iso}" "${riso_archive}")
    add_test(NAME reverse_windows_riso_probe
      COMMAND reverse_windows_boot_probe --riso "${riso_archive}" --verify-riso --steps 40)
    set_tests_properties(reverse_windows_riso_codec reverse_windows_riso_real_iso_boot
      reverse_windows_riso_probe PROPERTIES TIMEOUT 120)
    set_tests_properties(reverse_windows_riso_probe PROPERTIES
      PASS_REGULAR_EXPRESSION "\"compressed_media_mounted\":true.*\"machine\":\\{\"status\":\"halted\",\"instructions\":3,.*\"cpuid_vendor\":\"GenuineIntel\"")
  endif()
  add_executable(reverse_windows_linux_boot_probe tests/linux_boot_probe.cpp)
  target_link_libraries(reverse_windows_linux_boot_probe PRIVATE reverse_windows_component_headers)
  # The same probe built like the phone's library (Éter Next, seeded Ether, Éter's own sources).
  add_executable(reverse_windows_linux_boot_probe_phone tests/linux_boot_probe.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_linux_boot_probe_phone PRIVATE MUNDO_X_PC_ETHER_NEXT=1
    REVERSE_WINDOWS_SEEDED_ETHER=1)
  target_compile_options(reverse_windows_linux_boot_probe_phone PRIVATE -frounding-math)
  target_link_libraries(reverse_windows_linux_boot_probe_phone PRIVATE reverse_windows_component_headers)
  add_executable(reverse_windows_linux_boot_probe_ubuntu tests/linux_boot_probe.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_linux_boot_probe_ubuntu PRIVATE MUNDO_X_PC_ETHER_NEXT=1
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1 REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)
  target_compile_options(reverse_windows_linux_boot_probe_ubuntu PRIVATE -frounding-math)
  target_link_libraries(reverse_windows_linux_boot_probe_ubuntu PRIVATE reverse_windows_component_headers)
  add_executable(reverse_windows_pc_power_test tests/pc_power_test.cpp)
  target_link_libraries(reverse_windows_pc_power_test PRIVATE reverse_windows_component_headers)
  add_test(NAME prime_pc_acpi_interrupts COMMAND reverse_windows_pc_power_test)
  add_executable(prime_pc_board tests/prime_pc_board.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(prime_pc_board PRIVATE MUNDO_X_PC_ETHER_NEXT=1
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1 REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)
  target_compile_options(prime_pc_board PRIVATE -frounding-math)
  target_link_libraries(prime_pc_board PRIVATE reverse_windows_component_headers)
  add_executable(reverse_windows_lab_engine_test tests/lab_engine_test.cpp)
  target_link_libraries(reverse_windows_lab_engine_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_lab_engine COMMAND reverse_windows_lab_engine_test)
  set_tests_properties(reverse_windows_lab_engine PROPERTIES TIMEOUT 900)
  add_executable(reverse_windows_android_boot_session_test tests/android_boot_session_test.cpp)
  target_link_libraries(reverse_windows_android_boot_session_test PRIVATE reverse_windows_component_headers)
  add_executable(reverse_windows_windows_bugcheck_capture_test tests/windows_bugcheck_capture_test.cpp)
  target_link_libraries(reverse_windows_windows_bugcheck_capture_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_windows_bugcheck_capture
    COMMAND reverse_windows_windows_bugcheck_capture_test "${CMAKE_CURRENT_BINARY_DIR}/bugcheck-capture-reports")
  add_executable(reverse_windows_boot_wait_probe_test tests/windows_boot_wait_probe_test.cpp)
  target_link_libraries(reverse_windows_boot_wait_probe_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_boot_wait_probe COMMAND reverse_windows_boot_wait_probe_test)
  set_tests_properties(reverse_windows_boot_wait_probe PROPERTIES TIMEOUT 30)
  add_executable(reverse_windows_windows_bugcheck_session_test
    tests/windows_bugcheck_session_test.cpp qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp)
  target_compile_definitions(reverse_windows_windows_bugcheck_session_test PRIVATE
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  target_link_libraries(reverse_windows_windows_bugcheck_session_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_windows_bugcheck_session_fixture
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_bugcheck_session_fixture.py"
      "${CMAKE_CURRENT_BINARY_DIR}/bugcheck-session-fixtures")
  set_tests_properties(reverse_windows_windows_bugcheck_session_fixture PROPERTIES FIXTURES_SETUP bugcheck_session)
  add_test(NAME reverse_windows_windows_bugcheck_session
    COMMAND reverse_windows_windows_bugcheck_session_test "${CMAKE_CURRENT_BINARY_DIR}/bugcheck-session-fixtures"
      "${CMAKE_CURRENT_BINARY_DIR}/bugcheck-session-reports")
  set_tests_properties(reverse_windows_windows_bugcheck_session PROPERTIES FIXTURES_REQUIRED bugcheck_session TIMEOUT 120)
  set_tests_properties(reverse_windows_windows_bugcheck_capture PROPERTIES TIMEOUT 120)
  add_executable(reverse_windows_boot_black_box_integration_test tests/boot_black_box_integration_test.cpp)
  target_include_directories(reverse_windows_boot_black_box_integration_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME reverse_windows_boot_black_box_integration COMMAND reverse_windows_boot_black_box_integration_test)
  add_test(NAME reverse_windows_android_engine_turn
    COMMAND reverse_windows_android_boot_session_test --verify-engine-turn)
  if(TARGET reverse_windows_riso_fixture)
    add_dependencies(reverse_windows_android_boot_session_test reverse_windows_riso_fixture)
    add_test(NAME reverse_windows_android_riso_boot
      COMMAND reverse_windows_android_boot_session_test --riso "${riso_iso}" "${riso_archive}")
    set_tests_properties(reverse_windows_android_riso_boot PROPERTIES TIMEOUT 60)
  endif()
  set(android_boot_fixture "${CMAKE_CURRENT_BINARY_DIR}/android-c03-boot.iso")
  add_test(NAME reverse_windows_android_synthetic_iso
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/c10_android_boot_iso.py"
      "${android_boot_fixture}")
  set_tests_properties(reverse_windows_android_synthetic_iso PROPERTIES FIXTURES_SETUP android_boot_iso)
  add_executable(reverse_windows_seeded_boot_test tests/android_boot_session_test.cpp)
  target_compile_definitions(reverse_windows_seeded_boot_test PRIVATE REVERSE_WINDOWS_SEEDED_ETHER=1)
  target_link_libraries(reverse_windows_seeded_boot_test PRIVATE reverse_windows_component_headers)
  set(android_prime_fixture "${CMAKE_CURRENT_BINARY_DIR}/android-prime-2tb.iso")
  add_test(NAME reverse_windows_android_prime_2tb_iso
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/c10_android_boot_iso.py"
      "${android_prime_fixture}" --qssd-2tb)
  set_tests_properties(reverse_windows_android_prime_2tb_iso PROPERTIES FIXTURES_SETUP android_prime_2tb)
  add_test(NAME reverse_windows_android_seeded_field
    COMMAND reverse_windows_seeded_boot_test --seeded-field "${android_prime_fixture}")
  set_tests_properties(reverse_windows_android_seeded_field PROPERTIES FIXTURES_REQUIRED android_prime_2tb TIMEOUT 60)
  add_test(NAME reverse_windows_android_bios_iso_qssd
    COMMAND reverse_windows_android_boot_session_test "${android_boot_fixture}"
      "${CMAKE_CURRENT_BINARY_DIR}/c03-boot-evidence.json")
  set_tests_properties(reverse_windows_android_bios_iso_qssd PROPERTIES
    FIXTURES_REQUIRED android_boot_iso FIXTURES_SETUP ram_pressure_report TIMEOUT 60)
  add_test(NAME reverse_windows_android_ram_pressure_diagnostic
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ram_pressure_diagnostic.py"
      "${CMAKE_CURRENT_BINARY_DIR}/c03-boot-evidence.json")
  set_tests_properties(reverse_windows_android_ram_pressure_diagnostic PROPERTIES
    FIXTURES_REQUIRED ram_pressure_report)
  add_test(NAME reverse_windows_prime_boot_profile
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/prime_boot_profile.py"
      "$<TARGET_FILE:reverse_windows_boot_probe>"
      --evidence "${CMAKE_CURRENT_BINARY_DIR}/prime-c02-boot-profile.json")
  set_tests_properties(reverse_windows_prime_boot_profile PROPERTIES TIMEOUT 90)
  add_executable(reverse_windows_atapi_cdrom_guest_test tests/atapi_cdrom_guest_test.cpp)
  target_link_libraries(reverse_windows_atapi_cdrom_guest_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_android_atapi_guest COMMAND reverse_windows_atapi_cdrom_guest_test)
  set_tests_properties(reverse_windows_android_atapi_guest PROPERTIES TIMEOUT 60)
  add_executable(reverse_windows_protected_entry_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_group6_0f00_test.cpp")
  target_link_libraries(reverse_windows_protected_entry_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_protected_entry_stack COMMAND reverse_windows_protected_entry_test)
  set_tests_properties(reverse_windows_protected_entry_stack PROPERTIES TIMEOUT 60)
  add_executable(reverse_windows_protected_real_transition_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_protected_real_transition_test.cpp")
  target_link_libraries(reverse_windows_protected_real_transition_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_protected_real_transition COMMAND reverse_windows_protected_real_transition_test)
  set_tests_properties(reverse_windows_protected_real_transition PROPERTIES TIMEOUT 60)
  add_executable(reverse_windows_cpu_profile_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_cpu_profile_test.cpp")
  target_link_libraries(reverse_windows_cpu_profile_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_cpu_profile COMMAND reverse_windows_cpu_profile_test)
  # What the Intel-compatible profile declares about the processor, one
  # promise at a time, and the identity levels built from them.
  add_executable(reverse_windows_declared_identity_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_declared_identity_test.cpp")
  target_link_libraries(reverse_windows_declared_identity_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_declared_identity COMMAND reverse_windows_declared_identity_test)
  set_tests_properties(reverse_windows_declared_identity PROPERTIES TIMEOUT 120)
  # The common state domain of Mundo X (rules, Bridge X, the transformation
  # contract) and the first chain that lives in it: QSSD -> QRAM -> CPU.
  foreach(state_test IN ITEMS rule bridge_x)
    add_executable(reverse_windows_state_${state_test}_test
      "${REVERSE_MUNDO_X_ROOT}/native/tests/state/${state_test}_test.cpp")
    target_link_libraries(reverse_windows_state_${state_test}_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_state_${state_test} COMMAND reverse_windows_state_${state_test}_test)
    set_tests_properties(reverse_windows_state_${state_test} PROPERTIES TIMEOUT 240)
  endforeach()
  # Third chain: a processor waiting on a cause is parked until the cause changes.
  add_executable(reverse_windows_causal_wait_board_test tests/causal_wait_board_test.cpp)
  target_link_libraries(reverse_windows_causal_wait_board_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_causal_wait_board COMMAND reverse_windows_causal_wait_board_test)
  set_tests_properties(reverse_windows_causal_wait_board PROPERTIES TIMEOUT 600)
  add_executable(reverse_windows_rule_transfer_chain_test tests/rule_transfer_chain_test.cpp)
  target_link_libraries(reverse_windows_rule_transfer_chain_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_rule_transfer_chain COMMAND reverse_windows_rule_transfer_chain_test)
  set_tests_properties(reverse_windows_rule_transfer_chain PROPERTIES TIMEOUT 240)
  add_executable(reverse_windows_processor_identity_test tests/processor_identity_test.cpp)
  target_link_libraries(reverse_windows_processor_identity_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_processor_identity COMMAND reverse_windows_processor_identity_test)
  set_tests_properties(reverse_windows_processor_identity PROPERTIES TIMEOUT 240)
  add_executable(reverse_windows_lock_rmw_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_lock_rmw_test.cpp")
  target_link_libraries(reverse_windows_lock_rmw_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_lock_rmw COMMAND reverse_windows_lock_rmw_test)
  add_executable(reverse_windows_portable_interpreter_block_test tests/portable_interpreter_block_test.cpp)
  target_link_libraries(reverse_windows_portable_interpreter_block_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_portable_interpreter_block COMMAND reverse_windows_portable_interpreter_block_test)
  set_tests_properties(reverse_windows_portable_interpreter_block PROPERTIES TIMEOUT 60)
  foreach(cpu_test IN ITEMS x86_long_mode x86_long_null_ss x86_far_transfer64 x86_system64
                            x86_legacy_pae x86_rdtscp x86_popcnt_movbe x86_sse42 x86_pclmul x86_aes
                            x86_ether_rep_batch x86_ether_shift_loop x86_ether_counter_loop x86_pe_checksum_loop
                            x86_byte_range_scan x86_mulx_adx_chain x86_ether_cache_abi
                            x86_ether_jit_safety x86_ether_seeded_reads x86_laplace_cycle
                            x86_native_fuzz x86_ram_backing pc_video
                            pc_bios_keyboard boot_hotspots sparse_ram sparse_ram_pressure
                            ether_state_ram ether_state_ram_ranges pc_memory pc_memory_fabric)
    add_executable(reverse_windows_${cpu_test}_test
      "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/${cpu_test}_test.cpp")
    target_link_libraries(reverse_windows_${cpu_test}_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_${cpu_test} COMMAND reverse_windows_${cpu_test}_test)
  endforeach()
  # These need translated blocks and return 77 on a host without them.
  set_tests_properties(reverse_windows_x86_ether_cache_abi reverse_windows_x86_ether_jit_safety
    reverse_windows_x86_ether_seeded_reads reverse_windows_x86_laplace_cycle PROPERTIES SKIP_RETURN_CODE 77)
  # The native oracle needs an x86-64 Linux host and returns 77 elsewhere.
  set_tests_properties(reverse_windows_x86_native_fuzz PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
  foreach(lane_test IN ITEMS algebra workers board)
    set(lane_target reverse_windows_laplace_lanes_${lane_test})
    add_executable(${lane_target} tests/laplace_lanes/${lane_test}.cpp)
    target_include_directories(${lane_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(${lane_target} PRIVATE reverse_windows_component_headers)
    if(lane_test STREQUAL "board")
      add_test(NAME ${lane_target} COMMAND ${lane_target} 4)
    else()
      add_test(NAME ${lane_target} COMMAND ${lane_target})
    endif()
    set_tests_properties(${lane_target} PROPERTIES TIMEOUT 180)
  endforeach()
  add_executable(reverse_windows_smp_memory_order_test tests/smp_memory_order_test.cpp)
  target_link_libraries(reverse_windows_smp_memory_order_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_smp_memory_order COMMAND reverse_windows_smp_memory_order_test)
  set_tests_properties(reverse_windows_smp_memory_order PROPERTIES TIMEOUT 600)
  add_executable(reverse_windows_laplace_board_test tests/laplace_board_test.cpp)
  target_link_libraries(reverse_windows_laplace_board_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_laplace_board COMMAND reverse_windows_laplace_board_test)
  set_tests_properties(reverse_windows_laplace_board PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
  add_executable(reverse_windows_x86_ether_next_guest_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_ether_next_guest_test.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_x86_ether_next_guest_test PRIVATE MUNDO_X_PC_ETHER_NEXT=1)
  target_link_libraries(reverse_windows_x86_ether_next_guest_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_x86_ether_next_guest COMMAND reverse_windows_x86_ether_next_guest_test)
  # Production execution paths (ARM64 blocks, Ether-next, loop batches, Laplace,
  # branch preparation, bus-held rounds) against Cpu::step on random programs.
  add_executable(reverse_windows_x86_ether_fuzz_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_ether_fuzz_test.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
  target_compile_definitions(reverse_windows_x86_ether_fuzz_test PRIVATE MUNDO_X_PC_ETHER_NEXT=1)
  target_link_libraries(reverse_windows_x86_ether_fuzz_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_x86_ether_fuzz COMMAND reverse_windows_x86_ether_fuzz_test)
  set_tests_properties(reverse_windows_x86_ether_fuzz PROPERTIES TIMEOUT 900)
  add_executable(reverse_windows_prime_ether_arm64_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_ether_arm64_test.cpp")
  add_executable(reverse_windows_ether_core_rules_test
    "${REVERSE_MUNDO_X_ROOT}/native/tests/ether_rules.cpp")
  foreach(ether_test IN ITEMS reverse_windows_prime_ether_arm64_test reverse_windows_ether_core_rules_test)
    target_link_libraries(${ether_test} PRIVATE reverse_windows_component_headers)
    if(MSVC)
      target_compile_options(${ether_test} PRIVATE /O2)
    else()
      target_compile_options(${ether_test} PRIVATE -O2)
    endif()
  endforeach()
  # Laplace 10: loops answered from the law Ether describes, against single steps.
  add_executable(reverse_windows_evolution_law_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_evolution_law_test.cpp")
  target_link_libraries(reverse_windows_evolution_law_test PRIVATE reverse_windows_component_headers)
  if(MSVC)
    target_compile_options(reverse_windows_evolution_law_test PRIVATE /O2)
  else()
    target_compile_options(reverse_windows_evolution_law_test PRIVATE -O2)
  endif()
  add_test(NAME reverse_windows_evolution_law COMMAND reverse_windows_evolution_law_test)
  set_tests_properties(reverse_windows_evolution_law PROPERTIES TIMEOUT 300)
  # Laplace 11: the composer of laws. Its own mathematics, the original demon and InfiniteCore;
  # then the laws of x86 blocks composed and resolved, against single steps.
  add_executable(reverse_windows_laplace_composer_test
    "${REVERSE_MUNDO_X_ROOT}/native/tests/laplace/composer_test.cpp")
  add_executable(reverse_windows_law_composer_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_law_composer_test.cpp")
  # The same composer over loops that read and store memory: regions of QRAM, against single steps.
  add_executable(reverse_windows_memory_law_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_memory_law_test.cpp")
  foreach(composer_test IN ITEMS reverse_windows_laplace_composer_test reverse_windows_law_composer_test
          reverse_windows_memory_law_test)
    target_link_libraries(${composer_test} PRIVATE reverse_windows_component_headers)
    if(MSVC)
      target_compile_options(${composer_test} PRIVATE /O2)
    else()
      target_compile_options(${composer_test} PRIVATE -O2)
    endif()
  endforeach()
  add_test(NAME reverse_windows_laplace_composer COMMAND reverse_windows_laplace_composer_test)
  add_test(NAME reverse_windows_law_composer COMMAND reverse_windows_law_composer_test)
  set_tests_properties(reverse_windows_law_composer PROPERTIES TIMEOUT 300)
  add_test(NAME reverse_windows_memory_law COMMAND reverse_windows_memory_law_test)
  set_tests_properties(reverse_windows_memory_law PROPERTIES TIMEOUT 300)
  add_test(NAME reverse_windows_prime_ether_arm64 COMMAND reverse_windows_prime_ether_arm64_test)
  set_tests_properties(reverse_windows_prime_ether_arm64 PROPERTIES TIMEOUT 60)
  add_test(NAME reverse_windows_ether_core_rules COMMAND reverse_windows_ether_core_rules_test)
  add_executable(reverse_windows_x64_optical_qssd_test tests/x64_optical_qssd_test.cpp)
  target_link_libraries(reverse_windows_x64_optical_qssd_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_x64_optical_qssd COMMAND reverse_windows_x64_optical_qssd_test)

  foreach(fpu_test IN ITEMS x86_sse_fp32 x86_sse2_packed_oracle x86_c09r1_stage5_cvt_fxsr
            x86_sse_legacy_forms x86_mmx x86_x87_arithmetic_oracle x86_x87_state)
    add_executable(reverse_windows_${fpu_test}_test
      "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/${fpu_test}_test.cpp")
    target_link_libraries(reverse_windows_${fpu_test}_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_${fpu_test} COMMAND reverse_windows_${fpu_test}_test)
    set_tests_properties(reverse_windows_${fpu_test} PROPERTIES TIMEOUT 120)
  endforeach()

  add_test(NAME reverse_windows_real_x86_demo
    COMMAND reverse_windows_boot_probe --demo-x86 --steps 200000 --ram-mib 2048 --resident-mib 256)
  add_test(NAME reverse_windows_real_x64_demo
    COMMAND reverse_windows_boot_probe --demo-x64 --steps 200000 --ram-mib 2048 --resident-mib 256)

  add_executable(reverse_windows_bios_disk_test tests/bios_disk_guest_test.cpp)
  target_link_libraries(reverse_windows_bios_disk_test PRIVATE reverse_windows_component_headers)
  if(MSVC)
    target_compile_options(reverse_windows_bios_disk_test PRIVATE /W4)
  else()
    target_compile_options(reverse_windows_bios_disk_test PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME reverse_windows_x86_hdd_write_read_persist COMMAND reverse_windows_bios_disk_test)

  add_executable(reverse_windows_qssd_disk_test tests/qssd_disk_guest_test.cpp)
  target_link_libraries(reverse_windows_qssd_disk_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_sparse_atomic_reboot_x86 COMMAND reverse_windows_qssd_disk_test)
  add_executable(reverse_windows_qssd_seed_storage_test tests/qssd_seed_storage_test.cpp)
  target_link_libraries(reverse_windows_qssd_seed_storage_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_seed_storage COMMAND reverse_windows_qssd_seed_storage_test)
  add_executable(reverse_windows_prime_qssd_guest_test tests/prime_qssd_guest_test.cpp)
  target_link_libraries(reverse_windows_prime_qssd_guest_test PRIVATE reverse_windows_component_headers)
  target_compile_options(reverse_windows_prime_qssd_guest_test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O2>)
  add_test(NAME reverse_windows_prime_qssd_guest COMMAND reverse_windows_prime_qssd_guest_test)
  add_executable(reverse_windows_qssd_uefi_nvme_test tests/qssd_uefi_nvme_guest_test.cpp
    qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp)
  target_link_libraries(reverse_windows_qssd_uefi_nvme_test PRIVATE reverse_windows_component_headers)
  target_compile_definitions(reverse_windows_qssd_uefi_nvme_test PRIVATE
    REVERSE_WINDOWS_QRAM_PACKED=1 REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
  add_test(NAME reverse_windows_qssd_uefi_nvme COMMAND reverse_windows_qssd_uefi_nvme_test)
  add_test(NAME reverse_windows_qssd_uefi_usb3 COMMAND reverse_windows_qssd_uefi_nvme_test --usb3)
  add_test(NAME reverse_windows_qssd_nvme_gop COMMAND reverse_windows_qssd_uefi_nvme_test --modern)
  add_test(NAME reverse_windows_qssd_ahci COMMAND reverse_windows_qssd_uefi_nvme_test --ahci)
  add_test(NAME reverse_windows_qssd_uefi_esp COMMAND reverse_windows_qssd_uefi_nvme_test --esp)
  add_test(NAME reverse_windows_qssd_uefi_reset COMMAND reverse_windows_qssd_uefi_nvme_test --reset)
  add_executable(reverse_windows_qssd_nvme_power_test tests/qssd_nvme_power_test.cpp)
  target_link_libraries(reverse_windows_qssd_nvme_power_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_nvme_power COMMAND reverse_windows_qssd_nvme_power_test)
  add_executable(reverse_windows_qssd_nvme_msix_test tests/qssd_nvme_msix_guest_test.cpp)
  target_link_libraries(reverse_windows_qssd_nvme_msix_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_nvme_msix COMMAND reverse_windows_qssd_nvme_msix_test)
  add_executable(reverse_windows_qssd_nvme_volatile_features_test tests/qssd_nvme_volatile_features_test.cpp)
  target_link_libraries(reverse_windows_qssd_nvme_volatile_features_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_nvme_volatile_features COMMAND reverse_windows_qssd_nvme_volatile_features_test)
  add_executable(reverse_windows_qssd_nvme_stream_test tests/qssd_nvme_stream_test.cpp)
  target_link_libraries(reverse_windows_qssd_nvme_stream_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_nvme_stream COMMAND reverse_windows_qssd_nvme_stream_test)
  add_executable(reverse_windows_pci_write_journal_test tests/pci_config_write_journal_test.cpp)
  target_include_directories(reverse_windows_pci_write_journal_test PRIVATE src)
  add_test(NAME reverse_windows_pci_write_journal COMMAND reverse_windows_pci_write_journal_test)
  add_executable(reverse_windows_qssd_uefi_mor_test tests/qssd_uefi_mor_test.cpp)
  target_link_libraries(reverse_windows_qssd_uefi_mor_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_uefi_mor COMMAND reverse_windows_qssd_uefi_mor_test)
  add_executable(reverse_windows_qssd_ntfs_import_test tests/qssd_ntfs_import_test.cpp)
  target_link_libraries(reverse_windows_qssd_ntfs_import_test PRIVATE reverse_windows_component_headers)
  if(PRIME_LIBTPMS_ROOT)
    add_test(NAME reverse_windows_qssd_uefi_tcg2 COMMAND reverse_windows_qssd_uefi_nvme_test --tcg2)
    add_executable(reverse_windows_prime_tpm_backend_test tests/prime_tpm_backend_test.cpp)
    target_link_libraries(reverse_windows_prime_tpm_backend_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_prime_tpm_backend COMMAND reverse_windows_prime_tpm_backend_test)
  endif()
  add_executable(reverse_windows_qssd_uefi_smbios_test tests/qssd_uefi_smbios_test.cpp)
  target_link_libraries(reverse_windows_qssd_uefi_smbios_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_uefi_smbios COMMAND reverse_windows_qssd_uefi_smbios_test)
  add_executable(reverse_windows_qssd_uefi_windows_requests_test tests/qssd_uefi_windows_requests_test.cpp)
  target_link_libraries(reverse_windows_qssd_uefi_windows_requests_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_uefi_windows_requests COMMAND reverse_windows_qssd_uefi_windows_requests_test)

  add_executable(reverse_windows_qssd_uefi_ram_stability_test tests/qssd_uefi_ram_stability_test.cpp)
  target_link_libraries(reverse_windows_qssd_uefi_ram_stability_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_qssd_uefi_ram_stability
    COMMAND reverse_windows_qssd_uefi_ram_stability_test "${CMAKE_CURRENT_BINARY_DIR}")
  if(PRIME_OPENSSL_ROOT)
    add_executable(reverse_windows_qssd_uefi_auth_test tests/qssd_uefi_auth_test.cpp)
    target_link_libraries(reverse_windows_qssd_uefi_auth_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_qssd_uefi_auth COMMAND reverse_windows_qssd_uefi_auth_test)
    add_executable(reverse_windows_qssd_secure_boot_test tests/qssd_uefi_secure_boot_test.cpp)
    target_link_libraries(reverse_windows_qssd_secure_boot_test PRIVATE reverse_windows_component_headers)
    add_test(NAME reverse_windows_qssd_secure_boot COMMAND reverse_windows_qssd_secure_boot_test)
  endif()
  set_tests_properties(reverse_windows_prime_qssd_guest PROPERTIES TIMEOUT 90)
  add_executable(reverse_windows_prime_vbe_guest_test tests/prime_vbe_guest_test.cpp)
  target_link_libraries(reverse_windows_prime_vbe_guest_test PRIVATE reverse_windows_component_headers)
  target_compile_options(reverse_windows_prime_vbe_guest_test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O2>)
  add_test(NAME reverse_windows_prime_vbe_guest COMMAND reverse_windows_prime_vbe_guest_test)
  set_tests_properties(reverse_windows_prime_vbe_guest PROPERTIES TIMEOUT 90)
  add_executable(reverse_windows_prime_gpu_guest_test tests/prime_gpu_guest_test.cpp)
  target_link_libraries(reverse_windows_prime_gpu_guest_test PRIVATE reverse_windows_component_headers)
  target_compile_options(reverse_windows_prime_gpu_guest_test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O2>)
  if(ANDROID AND CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|x86_64)$")
    target_link_options(reverse_windows_prime_gpu_guest_test PRIVATE
      "-Wl,-z,max-page-size=16384" "-Wl,-z,common-page-size=16384")
  endif()
  add_test(NAME reverse_windows_prime_gpu_guest COMMAND reverse_windows_prime_gpu_guest_test)
  set_tests_properties(reverse_windows_prime_gpu_guest PROPERTIES TIMEOUT 60
    ENVIRONMENT "EGL_PLATFORM=surfaceless")
  add_executable(reverse_windows_primevgc_transfer_test tests/gpu_vram_transfer_test.cpp)
  target_link_libraries(reverse_windows_primevgc_transfer_test PRIVATE reverse_windows_component_headers)
  target_compile_options(reverse_windows_primevgc_transfer_test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O3>)
  add_test(NAME reverse_windows_primevgc_transfer COMMAND reverse_windows_primevgc_transfer_test)
  add_test(NAME reverse_windows_primevgc_parallel_transfer
    COMMAND reverse_windows_primevgc_transfer_test --verify-parallel)
  set_tests_properties(reverse_windows_primevgc_transfer reverse_windows_primevgc_parallel_transfer PROPERTIES TIMEOUT 60)
  add_executable(reverse_windows_primevgc_compute_test tests/gpu_calculo_benchmark.cpp)
  target_link_libraries(reverse_windows_primevgc_compute_test PRIVATE reverse_windows_component_headers)
  target_compile_options(reverse_windows_primevgc_compute_test PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/O2,-O3>)
  add_test(NAME reverse_windows_primevgc_compute COMMAND reverse_windows_primevgc_compute_test)
  set_tests_properties(reverse_windows_primevgc_compute PROPERTIES TIMEOUT 60)
  # Compile the authentic x86 guest IDT test from the pinned Mundo X CPU
  # source, not a duplicated/shadow implementation in REVERSE Windows.
  add_executable(reverse_windows_c04_guest_idt
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_idt_c04_test.cpp")
  target_link_libraries(reverse_windows_c04_guest_idt PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c04_real_guest_idt COMMAND reverse_windows_c04_guest_idt)
  add_executable(reverse_windows_c05_guest_cpl3
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_cpl_c05_test.cpp")
  target_link_libraries(reverse_windows_c05_guest_cpl3 PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c05_real_cpl3_tss COMMAND reverse_windows_c05_guest_cpl3)
  add_executable(reverse_windows_windows_boot_readiness_test tests/windows_boot_readiness_test.cpp)
  target_link_libraries(reverse_windows_windows_boot_readiness_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_windows_boot_readiness COMMAND reverse_windows_windows_boot_readiness_test)
  add_executable(reverse_windows_laplace_codec_guest_test tests/laplace_codec_guest_test.cpp)
  target_link_libraries(reverse_windows_laplace_codec_guest_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_laplace_codec_guest COMMAND reverse_windows_laplace_codec_guest_test
           "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/laplace_codec/guest.bin"
           "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/laplace_codec/casos.bin")
  add_executable(reverse_windows_windows_user_exceptions_test tests/windows_user_exceptions_test.cpp)
  target_link_libraries(reverse_windows_windows_user_exceptions_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_windows_user_exceptions COMMAND reverse_windows_windows_user_exceptions_test)
  add_executable(reverse_windows_session_timeline_test tests/session_timeline_test.cpp)
  target_include_directories(reverse_windows_session_timeline_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME reverse_windows_session_timeline COMMAND reverse_windows_session_timeline_test)
  add_executable(reverse_windows_ap_boot_readiness_test tests/windows_boot_ap_readiness_test.cpp)
  target_link_libraries(reverse_windows_ap_boot_readiness_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_ap_boot_readiness COMMAND reverse_windows_ap_boot_readiness_test)

  add_executable(reverse_windows_c06_motherboard_guest_test tests/c06_motherboard_guest_test.cpp)
  target_link_libraries(reverse_windows_c06_motherboard_guest_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c06_real_motherboard COMMAND reverse_windows_c06_motherboard_guest_test)
  add_executable(reverse_windows_lapic_timer_contract_test tests/lapic_timer_contract_test.cpp)
  target_link_libraries(reverse_windows_lapic_timer_contract_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_lapic_timer_contract COMMAND reverse_windows_lapic_timer_contract_test)
  set_tests_properties(reverse_windows_lapic_timer_contract PROPERTIES TIMEOUT 30)
  add_executable(reverse_windows_timer_diagnostic_test tests/timer_diagnostic_test.cpp)
  target_link_libraries(reverse_windows_timer_diagnostic_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_timer_diagnostic COMMAND reverse_windows_timer_diagnostic_test)
  set_tests_properties(reverse_windows_timer_diagnostic PROPERTIES TIMEOUT 30)
  add_executable(reverse_windows_smp_guest_test tests/smp_guest_test.cpp)
  target_link_libraries(reverse_windows_smp_guest_test PRIVATE reverse_windows_component_headers)
  add_executable(reverse_windows_ci_mulsub32_smp_test tests/ci_mulsub32_smp_test.cpp)
  target_link_libraries(reverse_windows_ci_mulsub32_smp_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_ci_mulsub32_smp COMMAND reverse_windows_ci_mulsub32_smp_test)
  add_executable(reverse_windows_laplace_ci_smp_test tests/ci_mulsub32_smp_test.cpp)
  target_link_libraries(reverse_windows_laplace_ci_smp_test PRIVATE reverse_windows_component_headers)
  target_compile_definitions(reverse_windows_laplace_ci_smp_test PRIVATE REVERSE_TEST_LAPLACE_CI=1)
  add_test(NAME reverse_windows_laplace_ci_smp COMMAND reverse_windows_laplace_ci_smp_test)
  add_executable(reverse_windows_ci_mulsub32_handoff_test tests/ci_mulsub32_smp_test.cpp)
  target_link_libraries(reverse_windows_ci_mulsub32_handoff_test PRIVATE reverse_windows_component_headers)
  target_compile_definitions(reverse_windows_ci_mulsub32_handoff_test PRIVATE MUNDO_X_ETHER_CHAIN_CI_HANDOFF=1)
  add_test(NAME reverse_windows_ci_mulsub32_handoff COMMAND reverse_windows_ci_mulsub32_handoff_test)
  add_executable(reverse_windows_work_clock_test tests/work_clock_test.cpp)
  target_link_libraries(reverse_windows_work_clock_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_work_clock_contract COMMAND reverse_windows_work_clock_test --contract)
  add_test(NAME reverse_windows_work_clock_broadcast COMMAND reverse_windows_work_clock_test --broadcast)
  add_test(NAME reverse_windows_work_clock_threaded COMMAND reverse_windows_work_clock_test --threaded)
  add_executable(reverse_windows_jit_cache_governor_test tests/jit_cache_governor_test.cpp)
  target_link_libraries(reverse_windows_jit_cache_governor_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_jit_cache_governor COMMAND reverse_windows_jit_cache_governor_test)
  add_executable(reverse_windows_zero_fill_burst_test tests/zero_fill_burst_test.cpp)
  target_link_libraries(reverse_windows_zero_fill_burst_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_zero_fill_burst COMMAND reverse_windows_zero_fill_burst_test)
  # Laplace 10: a range zeroed as one transformation, against single instructions.
  add_executable(reverse_windows_zero_region_test tests/zero_region_test.cpp)
  target_link_libraries(reverse_windows_zero_region_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_zero_region COMMAND reverse_windows_zero_region_test)
  # Laplace 10 and time on the real board: the APIC timer in the middle of a loop answered by law.
  add_executable(reverse_windows_evolution_time_board_test tests/evolution_time_board_test.cpp)
  target_link_libraries(reverse_windows_evolution_time_board_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_evolution_time_board COMMAND reverse_windows_evolution_time_board_test)
  set_tests_properties(reverse_windows_zero_region PROPERTIES TIMEOUT 300)
  set_tests_properties(reverse_windows_work_clock_broadcast PROPERTIES TIMEOUT 120)
  add_test(NAME reverse_windows_smp_guest COMMAND reverse_windows_smp_guest_test)
  add_test(NAME reverse_windows_smp_sixteen_on_seven COMMAND reverse_windows_smp_guest_test --test-sixteen-on-seven)
  add_test(NAME reverse_windows_infinitecore_matrix COMMAND reverse_windows_smp_guest_test --test-infinitecore-matrix)
  add_test(NAME reverse_windows_infinitecore_seeded COMMAND reverse_windows_smp_guest_test --test-infinitecore-seeded)
  set_tests_properties(reverse_windows_infinitecore_matrix reverse_windows_infinitecore_seeded PROPERTIES TIMEOUT 120)
  add_executable(reverse_windows_smp_pause_rtc_bench tests/smp_pause_rtc_bench.cpp)
  target_link_libraries(reverse_windows_smp_pause_rtc_bench PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_smp_pause_budget COMMAND reverse_windows_smp_pause_rtc_bench --verify)
  add_test(NAME reverse_windows_qram_supervisor COMMAND reverse_windows_smp_guest_test --test-qram-supervisor)
  set_tests_properties(reverse_windows_smp_guest PROPERTIES TIMEOUT 30)
  add_executable(reverse_windows_ether_x86_sessions_test tests/ether_x86_sessions_test.cpp)
  target_link_libraries(reverse_windows_ether_x86_sessions_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_ether_x86_sessions COMMAND reverse_windows_ether_x86_sessions_test)
  set_tests_properties(reverse_windows_ether_x86_sessions PROPERTIES TIMEOUT 30)

  add_executable(reverse_windows_c07_ata_guest_test tests/c07_ata_guest_test.cpp)
  target_link_libraries(reverse_windows_c07_ata_guest_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c07_pci_ata_qssd_pio_irq COMMAND reverse_windows_c07_ata_guest_test)

  # Use the exact pinned Mundo X guest port instructions, not a forked CPU.
  add_executable(reverse_windows_c07_cpu_port_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_port_pio_c07_test.cpp")
  target_link_libraries(reverse_windows_c07_cpu_port_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c07_cpu_real_rep_pio COMMAND reverse_windows_c07_cpu_port_test)

  add_executable(reverse_windows_c08_maintenance_test tests/c08_qssd_maintenance_test.cpp)
  target_link_libraries(reverse_windows_c08_maintenance_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c08_verified_checkpoint_compaction
    COMMAND reverse_windows_c08_maintenance_test)

  add_executable(reverse_windows_c08_benchmark tests/c08_raw_vs_qssd_benchmark.cpp)
  target_link_libraries(reverse_windows_c08_benchmark PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c08_raw_vs_qssd_benchmark
    COMMAND reverse_windows_c08_benchmark)

  # Source is taken from the exact pinned Mundo X authority, not a duplicate
  # CPU decoder. C09 traces are opt-in and cannot change x86 semantics.
  add_executable(reverse_windows_c09_cpu_trace
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_trace_c09_test.cpp")
  target_link_libraries(reverse_windows_c09_cpu_trace PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09_cpu_precise_step_trace
    COMMAND reverse_windows_c09_cpu_trace)

  add_executable(reverse_windows_c09_hardware_trace_test tests/c09_hardware_trace_test.cpp)
  target_link_libraries(reverse_windows_c09_hardware_trace_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09_real_hardware_trace
    COMMAND reverse_windows_c09_hardware_trace_test)

  # Compile the FPU, FXSAVE and SSE2 tests from the pinned Mundo X checkout.
  add_executable(reverse_windows_c09r1_daz_ftz_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage4_daz_ftz_test.cpp")
  target_link_libraries(reverse_windows_c09r1_daz_ftz_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_daz_ftz_mxcsr
    COMMAND reverse_windows_c09r1_daz_ftz_test)

  add_executable(reverse_windows_c09r1_stage4_mxcsr_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage4_mxcsr_test.cpp")
  target_link_libraries(reverse_windows_c09r1_stage4_mxcsr_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_stage4_daz_ftz_oracles COMMAND reverse_windows_c09r1_stage4_mxcsr_test)

  add_executable(reverse_windows_c09r1_stage4_x87_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage4_x87_test.cpp")
  target_link_libraries(reverse_windows_c09r1_stage4_x87_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_stage4_x87_pc_rc_stack COMMAND reverse_windows_c09r1_stage4_x87_test)

  add_executable(reverse_windows_c09r1_stage4_packed_cvt_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage4_packed_cvt_test.cpp")
  target_link_libraries(reverse_windows_c09r1_stage4_packed_cvt_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_stage4_packed_cvt_mxcsr COMMAND reverse_windows_c09r1_stage4_packed_cvt_test)

  add_executable(reverse_windows_c09r1_stage4_sse2_misc_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage4_sse2_misc_test.cpp")
  target_link_libraries(reverse_windows_c09r1_stage4_sse2_misc_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_stage4_sse2_cmp_shuffle COMMAND reverse_windows_c09r1_stage4_sse2_misc_test)

  add_executable(reverse_windows_c09r1_sse2_fp_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage3_fp_test.cpp")
  target_link_libraries(reverse_windows_c09r1_sse2_fp_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_binary64_mxcsr_xm_ud
    COMMAND reverse_windows_c09r1_sse2_fp_test)

  add_executable(reverse_windows_c09r1_ring3_fpu_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage3_ring3_test.cpp")
  target_link_libraries(reverse_windows_c09r1_ring3_fpu_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_cpl3_tss_fpu_fxsave
    COMMAND reverse_windows_c09r1_ring3_fpu_test)

  add_executable(reverse_windows_c09r1_exact_x87_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage3_x87_precision_test.cpp")
  target_link_libraries(reverse_windows_c09r1_exact_x87_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_x87_ieee_to_ext80_oracle
    COMMAND reverse_windows_c09r1_exact_x87_test)

  add_executable(reverse_windows_c09r1_x87_mf_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_stage3_x87_mf_test.cpp")
  target_link_libraries(reverse_windows_c09r1_x87_mf_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_x87_deferred_mf
    COMMAND reverse_windows_c09r1_x87_mf_test)

  add_executable(reverse_windows_c09r1_fxstate_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_fxstate_test.cpp")
  target_link_libraries(reverse_windows_c09r1_fxstate_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_x87_fxsave_context
    COMMAND reverse_windows_c09r1_fxstate_test)

  add_executable(reverse_windows_c09r1_sse2_packed_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_sse2_packed_test.cpp")
  target_link_libraries(reverse_windows_c09r1_sse2_packed_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_sse2_integer_packed
    COMMAND reverse_windows_c09r1_sse2_packed_test)

  add_executable(reverse_windows_c09r1_simd_subset
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_c09r1_xmm_subset_test.cpp")
  target_link_libraries(reverse_windows_c09r1_simd_subset PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r1_xmm_mxcsr_subset
    COMMAND reverse_windows_c09r1_simd_subset)

  add_executable(reverse_windows_c09r_cpu_features
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/x86_windows10_c09r_cpu_readiness_test.cpp")
  target_link_libraries(reverse_windows_c09r_cpu_features PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_c09r_real_cpu_cx16_prefetchw
    COMMAND reverse_windows_c09r_cpu_features)

  add_test(NAME reverse_windows_c09r_iso_free_hardware_preflight
    COMMAND reverse_windows_c09r_hardware_preflight --self-test)

  set_tests_properties(reverse_windows_real_x86_demo reverse_windows_real_x64_demo
                       reverse_windows_x86_hdd_write_read_persist
                       reverse_windows_qssd_sparse_atomic_reboot_x86
                       reverse_windows_c04_real_guest_idt
                       reverse_windows_c05_real_cpl3_tss
                       reverse_windows_c06_real_motherboard
                       reverse_windows_c07_pci_ata_qssd_pio_irq
                       reverse_windows_c07_cpu_real_rep_pio
                       reverse_windows_c08_verified_checkpoint_compaction
                       reverse_windows_c08_raw_vs_qssd_benchmark
                       reverse_windows_c09_cpu_precise_step_trace
                       reverse_windows_c09_real_hardware_trace
                       reverse_windows_c09r_iso_free_hardware_preflight
                       reverse_windows_c09r_real_cpu_cx16_prefetchw
                       reverse_windows_c09r1_xmm_mxcsr_subset
                       reverse_windows_c09r1_x87_fxsave_context
                       reverse_windows_c09r1_sse2_integer_packed
                       reverse_windows_c09r1_binary64_mxcsr_xm_ud
                       reverse_windows_c09r1_cpl3_tss_fpu_fxsave
                       reverse_windows_c09r1_x87_ieee_to_ext80_oracle
                       reverse_windows_c09r1_x87_deferred_mf
                       reverse_windows_c09r1_stage4_daz_ftz_oracles
                       reverse_windows_c09r1_stage4_x87_pc_rc_stack
                       reverse_windows_c09r1_stage4_packed_cvt_mxcsr
                       reverse_windows_c09r1_stage4_sse2_cmp_shuffle
                       reverse_windows_c09r1_daz_ftz_mxcsr PROPERTIES TIMEOUT 120)
endif()
