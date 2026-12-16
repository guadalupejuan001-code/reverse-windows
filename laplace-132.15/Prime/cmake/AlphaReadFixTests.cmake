# Alpha v1 read-path corrections: preserve every original test and add direct
# contracts for compact resolution, emitted ARM64 reads and transport bounds.
foreach(read_contract IN ITEMS ether_read_resolution x86_ether_compact_reads)
  add_executable(reverse_windows_${read_contract}_test
    "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/${read_contract}_test.cpp")
  target_link_libraries(reverse_windows_${read_contract}_test PRIVATE
    reverse_windows_component_headers)
  add_test(NAME reverse_windows_${read_contract} COMMAND reverse_windows_${read_contract}_test)
  set_tests_properties(reverse_windows_${read_contract} PROPERTIES TIMEOUT 180)
endforeach()
set_tests_properties(reverse_windows_x86_ether_compact_reads PROPERTIES SKIP_RETURN_CODE 77)

add_executable(reverse_windows_transport512_boundary_test tests/transport512_boundary_test.cpp)
target_include_directories(reverse_windows_transport512_boundary_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src" "${REVERSE_MUNDO_X_ROOT}/pc-android/native")
add_dependencies(reverse_windows_transport512_boundary_test reverse_windows_verify_mundo_x)
add_test(NAME reverse_windows_transport512_boundary COMMAND reverse_windows_transport512_boundary_test)
set_tests_properties(reverse_windows_transport512_boundary PROPERTIES TIMEOUT 180)

# The normal build keeps the same global transport policy in every translation
# unit. The measurement runner separately compiles this single-TU contract with
# the experimental policy enabled to check ON/OFF counter symmetry.
add_executable(reverse_windows_gpu_vram_transport_contract_test
  tests/gpu_vram_transport_contract_test.cpp)
target_link_libraries(reverse_windows_gpu_vram_transport_contract_test PRIVATE
  reverse_windows_component_headers)
add_test(NAME reverse_windows_gpu_vram_transport_contract
  COMMAND reverse_windows_gpu_vram_transport_contract_test)
set_tests_properties(reverse_windows_gpu_vram_transport_contract PROPERTIES TIMEOUT 180)

add_test(NAME reverse_windows_arm64_suite_gate
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_arm64_suite_test.py")
set_tests_properties(reverse_windows_arm64_suite_gate PROPERTIES TIMEOUT 60)
