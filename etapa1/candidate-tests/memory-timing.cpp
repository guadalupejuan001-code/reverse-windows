#define main memory_law_suite
#include "pc-android/native/tests/x86_memory_law_test.cpp"
#undef main
int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const unsigned offset = std::stoul(argv[1]);
  const unsigned order = std::stoul(argv[2]) % 2;
  auto pair_storage = std::make_unique<Pair>();
  auto& pair = *pair_storage;
  Random random{0xc0ffee};
  Bytes payload(1U << 20);
  for (auto& value : payload) value = std::uint8_t(random.next());
  pair.write(kPool + offset, payload.data(), payload.size());
  Asm a;
  a.add_memory(rax, rsi, 0);
  a.ri(0, rsi, 8);
  a.dec(rcx);
  a.jcc_back(5);
  const auto program = finish(a);
  std::array<std::vector<std::uint64_t>, 2> durations;
  std::array<Outcome, 2> outcomes;
  std::uint64_t governed = 0;
  {
    for (unsigned choice = 0; choice < 2; ++choice) {
      const auto which = (choice + order) % 2;
      auto& cpu = which == 0 ? pair.fast.cpu : pair.slow.cpu;
      cpu.memory.write_block(kCode, program.code.data(), program.code.size());
      cpu.regs[rax] = 123;
      cpu.regs[rsi] = kPool + offset;
      cpu.regs[rcx] = (1 << 20) / 8;
      cpu.eip = kCode;
      cpu.eflags = 2;
      cpu.halted = false;
      const auto steps = cpu.instructions;
      const auto clock = cpu.clock_cycles();
      const auto scans = (cpu.evolution_stats().memory_scan_steps + cpu.evolution_stats().memory_rule_sum_steps);
      const auto start = std::chrono::steady_clock::now();
      while (!cpu.halted && !cpu.fault) {
        if (!which && cpu.memory_law_candidate() && cpu.try_memory_law_batch(4096)) continue;
        cpu.step();
      }
      const auto elapsed = std::chrono::steady_clock::now() - start;
      durations[which].push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
      outcomes[which] = capture(cpu, steps);
      require(cpu.clock_cycles() - clock == cpu.instructions - steps, "work clock changed");
      if (which == 0) governed = cpu.evolution_stats().memory_scan_steps + cpu.evolution_stats().memory_rule_sum_steps - scans;
    }
    require(outcomes[0] == outcomes[1], "benchmark state differs");
  }
  const auto& o = outcomes[0];
  std::cout << "{\"governed\":" << governed << ",\"retired\":" << o.steps
            << ",\"scan_ns\":" << durations[0][0] << ",\"scalar_ns\":" << durations[1][0] << ",\"state\":[";
  for (auto reg : o.regs) std::cout << reg << ',';
  std::cout << o.rip << ',' << o.steps << ',' << o.cr2 << ',' << o.flags << ',' << o.halted << ',' << o.faulted << "]}\n";
}
