#!/bin/bash
# Host regression round: the two that failed first, then the composer, then Laplace 10's set.
B=${B:?pon B=/ruta/al/directorio/de/compilacion (cmake -S $P -B $B -G Ninja)}
cd $B
T="reverse_windows_memory_law_test reverse_windows_prime_ether_arm64_test reverse_windows_portable_interpreter_block_test reverse_windows_laplace_composer_test reverse_windows_law_composer_test reverse_windows_evolution_law_test reverse_windows_zero_region_test reverse_windows_evolution_time_board_test reverse_windows_zero_fill_burst_test reverse_windows_diagnostic_session_snapshot_test reverse_windows_x86_ether_fuzz_test reverse_windows_causal_wait_board_test reverse_windows_smp_guest_test reverse_windows_rule_transfer_chain_test"
ninja $T > build-ronda.log 2>&1 || { echo "BUILD FAILED"; grep -E "error|FAILED" build-ronda.log | head -20; exit 1; }
echo "BUILT"
for t in $T; do
  s=$(date +%s)
  timeout 1500 ./$t > run-$t.log 2>&1; rc=$?
  echo "$t rc=$rc $(( $(date +%s) - s ))s: $(grep -v '^$' run-$t.log | tail -1 | cut -c1-220)"
done
echo "RONDA DONE"
