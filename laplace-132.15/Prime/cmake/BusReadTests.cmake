# Buses/read refinement: unit contracts plus real motherboard integration.
foreach(bus_unit IN ITEMS pcie_endpoint vram_bus512)
  add_executable(reverse_windows_${bus_unit}_test tests/${bus_unit}_test.cpp)
  target_include_directories(reverse_windows_${bus_unit}_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME reverse_windows_${bus_unit} COMMAND reverse_windows_${bus_unit}_test)
  set_tests_properties(reverse_windows_${bus_unit} PROPERTIES TIMEOUT 90)
endforeach()

foreach(bus_integration IN ITEMS gpu_pcie_dma qssd_nvme_dma bus_board_integration)
  add_executable(reverse_windows_${bus_integration}_test tests/${bus_integration}_test.cpp)
  target_link_libraries(reverse_windows_${bus_integration}_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_${bus_integration} COMMAND reverse_windows_${bus_integration}_test)
  set_tests_properties(reverse_windows_${bus_integration} PROPERTIES TIMEOUT 180
    ENVIRONMENT "EGL_PLATFORM=surfaceless;LIBGL_ALWAYS_SOFTWARE=1")
endforeach()

target_compile_definitions(reverse_windows_gpu_pcie_dma_test PRIVATE
  REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1)

foreach(ram_contract IN ITEMS ram_bus_width ether_seeded_read_span)
  add_executable(reverse_windows_${ram_contract}_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/${ram_contract}_test.cpp")
  target_compile_definitions(reverse_windows_${ram_contract}_test PRIVATE MUNDO_X_PC_STATE_RAM=1)
  target_include_directories(reverse_windows_${ram_contract}_test PRIVATE
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native" "${REVERSE_MUNDO_X_ROOT}/native/include")
  target_link_libraries(reverse_windows_${ram_contract}_test PRIVATE Threads::Threads)
  add_dependencies(reverse_windows_${ram_contract}_test reverse_windows_verify_mundo_x)
  add_test(NAME reverse_windows_${ram_contract} COMMAND reverse_windows_${ram_contract}_test)
  set_tests_properties(reverse_windows_${ram_contract} PROPERTIES TIMEOUT 180)
endforeach()

add_executable(reverse_windows_ether_seeded_read_bench
  "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/ether_seeded_read_bench.cpp")
target_compile_definitions(reverse_windows_ether_seeded_read_bench PRIVATE MUNDO_X_PC_STATE_RAM=1)
target_include_directories(reverse_windows_ether_seeded_read_bench PRIVATE
  "${REVERSE_MUNDO_X_ROOT}/pc-android/native" "${REVERSE_MUNDO_X_ROOT}/native/include")
target_link_libraries(reverse_windows_ether_seeded_read_bench PRIVATE Threads::Threads)
add_dependencies(reverse_windows_ether_seeded_read_bench reverse_windows_verify_mundo_x)

add_executable(reverse_windows_vram_bus512_benchmark tests/vram_bus512_benchmark.cpp)
target_include_directories(reverse_windows_vram_bus512_benchmark PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_executable(reverse_windows_qssd_nvme_dma_bench tests/qssd_nvme_dma_bench.cpp)
target_link_libraries(reverse_windows_qssd_nvme_dma_bench PRIVATE reverse_windows_component_headers)

add_executable(reverse_windows_gpu_vram_bus512_benchmark tests/gpu_vram_bus512_benchmark.cpp)
target_link_libraries(reverse_windows_gpu_vram_bus512_benchmark PRIVATE reverse_windows_component_headers)

# What each payload mover carries on this host. The test runs the short plan
# of the device diagnostic and checks every mover for exact bytes; without
# arguments the executable prints the full table.
add_executable(reverse_windows_bus_caudal_bench tests/bus_caudal_bench.cpp)
target_include_directories(reverse_windows_bus_caudal_bench PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src" "${REVERSE_MUNDO_X_ROOT}/pc-android/native")
target_link_libraries(reverse_windows_bus_caudal_bench PRIVATE Threads::Threads)
add_dependencies(reverse_windows_bus_caudal_bench reverse_windows_verify_mundo_x)
add_executable(reverse_windows_bus_caudal_limit_test tests/bus_caudal_limit_test.cpp)
target_include_directories(reverse_windows_bus_caudal_limit_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src" "${REVERSE_MUNDO_X_ROOT}/pc-android/native")
target_link_libraries(reverse_windows_bus_caudal_limit_test PRIVATE Threads::Threads)
add_dependencies(reverse_windows_bus_caudal_limit_test reverse_windows_verify_mundo_x)
add_test(NAME reverse_windows_bus_caudal_limit COMMAND reverse_windows_bus_caudal_limit_test)
set_tests_properties(reverse_windows_bus_caudal_limit PROPERTIES TIMEOUT 120)
add_test(NAME reverse_windows_bus_caudal COMMAND reverse_windows_bus_caudal_bench --quick)
set_tests_properties(reverse_windows_bus_caudal PROPERTIES TIMEOUT 120
  PASS_REGULAR_EXPRESSION "BUS_CAUDAL_PASS sizes=8 lanes=2")
