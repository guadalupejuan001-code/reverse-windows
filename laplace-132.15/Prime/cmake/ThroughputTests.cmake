# Add full-path contracts without replacing or skipping any of the 162 tests
# registered by the verified baseline. ARM64 CI runs the complete inventory.
add_executable(reverse_windows_ether_throughput_test
  "${REVERSE_MUNDO_X_ROOT}/pc-android/native/tests/ether_throughput_test.cpp")
target_link_libraries(reverse_windows_ether_throughput_test PRIVATE reverse_windows_component_headers)
add_test(NAME reverse_windows_ether_throughput COMMAND reverse_windows_ether_throughput_test)
set_tests_properties(reverse_windows_ether_throughput PROPERTIES TIMEOUT 180)

foreach(contract IN ITEMS storage_throughput_contract prime_gpu_dma_present vram_transport_contract)
  add_executable(reverse_windows_${contract}_test "tests/${contract}_test.cpp")
  target_link_libraries(reverse_windows_${contract}_test PRIVATE reverse_windows_component_headers)
  add_test(NAME reverse_windows_${contract} COMMAND reverse_windows_${contract}_test)
  set_tests_properties(reverse_windows_${contract} PROPERTIES TIMEOUT 180)
endforeach()

add_executable(reverse_windows_storage_throughput_bench EXCLUDE_FROM_ALL
  tests/storage_throughput_bench.cpp)
target_link_libraries(reverse_windows_storage_throughput_bench PRIVATE reverse_windows_component_headers)
add_executable(reverse_windows_gpu_pipeline_throughput_benchmark EXCLUDE_FROM_ALL
  tests/gpu_pipeline_throughput_benchmark.cpp)
target_link_libraries(reverse_windows_gpu_pipeline_throughput_benchmark PRIVATE reverse_windows_component_headers)

add_executable(reverse_windows_vram_transport_benchmark EXCLUDE_FROM_ALL
  tests/vram_transport_benchmark.cpp)
target_link_libraries(reverse_windows_vram_transport_benchmark PRIVATE reverse_windows_component_headers)
