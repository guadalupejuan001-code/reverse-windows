cmake_minimum_required(VERSION 3.22)
project(reverse_windows_android LANGUAGES CXX)

get_filename_component(REVERSE_WINDOWS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)
include("${REVERSE_WINDOWS_ROOT}/cmake/RamBus.cmake")
include("${REVERSE_WINDOWS_ROOT}/cmake/CiCrypto.cmake")
include("${REVERSE_WINDOWS_ROOT}/cmake/WorkClock.cmake")
include("${REVERSE_WINDOWS_ROOT}/cmake/JitCache.cmake")
include("${REVERSE_WINDOWS_ROOT}/cmake/ZeroFill.cmake")
set(REVERSE_MUNDO_X_ROOT "${REVERSE_WINDOWS_ROOT}/deps/mundo-X" CACHE PATH "Pinned Mundo X source")
set(REVERSE_QSSD_ROOT "${REVERSE_WINDOWS_ROOT}/deps/Virtual-qSSD-" CACHE PATH "Pinned QSSD source")
set(REVERSE_GPU_VIRTUAL_ROOT "${REVERSE_WINDOWS_ROOT}/deps/GPU-VIRTUAL" CACHE PATH "Pinned GPU Virtual source")
set(REVERSE_REGRAPHICS_ROOT "${REVERSE_WINDOWS_ROOT}/deps/REVERSE-PC" CACHE PATH "Pinned REgraphics source")

foreach(required_header IN ITEMS
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/pc_machine.hpp"
    "${REVERSE_QSSD_ROOT}/include/qssd/state_bus.hpp"
    "${REVERSE_GPU_VIRTUAL_ROOT}/include/trabajo_fisico.hpp"
    "${REVERSE_REGRAPHICS_ROOT}/src/regraphics/guest_renderer.hpp")
    if(NOT EXISTS "${required_header}")
        message(FATAL_ERROR "Missing native component: ${required_header}. Check out config/dependencies.lock.json and run scripts/verify_deps.py.")
    endif()
endforeach()

find_package(Threads REQUIRED)
include("${REVERSE_WINDOWS_ROOT}/cmake/VerifyMundoX.cmake")
reverse_windows_pin_mundo_x("${REVERSE_WINDOWS_ROOT}/config/dependencies.lock.json" "${REVERSE_MUNDO_X_ROOT}")
add_library(reverse_windows_android SHARED
    native_machine.cpp
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_transform.cpp"
    "${REVERSE_MUNDO_X_ROOT}/native/src/ether_neon.cpp")
target_compile_features(reverse_windows_android PRIVATE cxx_std_17)
add_dependencies(reverse_windows_android reverse_windows_verify_mundo_x)
target_compile_definitions(reverse_windows_android PRIVATE MUNDO_X_PC_ETHER_NEXT=1 MUNDO_X_PC_STATE_RAM=1 REVERSE_WINDOWS_GLES_GUEST=1
    REVERSE_MUNDO_X_SOURCE_SHA="${REVERSE_MUNDO_X_SOURCE_SHA}")
option(REVERSE_WINDOWS_QRAM_PACKED "Select packed QRAM in the experimental APK" OFF)
option(REVERSE_WINDOWS_QRAM_ISO_REFERENCES "Reference verified matching pages from the mounted ISO" OFF)
if(REVERSE_WINDOWS_QRAM_PACKED)
    target_sources(reverse_windows_android PRIVATE
        "${REVERSE_WINDOWS_ROOT}/qram-lab/src/qram_prime_probe.cpp"
        "${REVERSE_WINDOWS_ROOT}/qram-lab/src/qram_prime_window.cpp")
    target_compile_definitions(reverse_windows_android PRIVATE REVERSE_WINDOWS_QRAM_PACKED=1)
    if(REVERSE_WINDOWS_QRAM_ISO_REFERENCES)
        target_compile_definitions(reverse_windows_android PRIVATE REVERSE_WINDOWS_QRAM_ISO_REFERENCES=1)
    endif()
else()
    include("${REVERSE_WINDOWS_ROOT}/cmake/QuantumRam.cmake")
    reverse_windows_add_quantum_ram("${REVERSE_WINDOWS_ROOT}")
    target_link_libraries(reverse_windows_android PRIVATE reverse_windows_quantum_ram)
    target_compile_definitions(reverse_windows_android PRIVATE REVERSE_WINDOWS_SEEDED_ETHER=1)
endif()
target_include_directories(reverse_windows_android PRIVATE
    "${REVERSE_WINDOWS_ROOT}/src"
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native"
    "${REVERSE_MUNDO_X_ROOT}/native/include"
    "${REVERSE_QSSD_ROOT}/include"
    "${REVERSE_GPU_VIRTUAL_ROOT}/include"
    "${REVERSE_REGRAPHICS_ROOT}/src")
target_link_libraries(reverse_windows_android PRIVATE Threads::Threads EGL GLESv2 z)
include("${REVERSE_WINDOWS_ROOT}/cmake/PlatformSecurity.cmake")
reverse_windows_link_platform_security(reverse_windows_android PRIVATE)
if(PRIME_OPENSSL_ROOT)
    target_link_options(reverse_windows_android PRIVATE "LINKER:--exclude-libs,libcrypto.a:libtpms.a")
endif()
target_compile_options(reverse_windows_android PRIVATE -fvisibility=hidden -frounding-math
    $<$<CONFIG:Debug>:-O2>)
