// The launcher substitutes this test input for the memory minimum in a private copy.
unsigned benchmark_minimum = 4;
#define main original_memory_law_test
#include "pc-android/native/tests/x86_memory_law_test.cpp"
#undef main

namespace {
void prepare(Cpu& cpu, unsigned remaining) {
  cpu.eip = kCode;
  cpu.halted = false;
  cpu.eflags = 2;
  cpu.regs[rax] = 13;
  cpu.regs[rsi] = kLarge;
  cpu.regs[rcx] = remaining + 1;
}

void bench_case(bool search, unsigned remaining, bool native_fallback) {
  Guest guest(true);
  auto& cpu = guest.cpu;
  cpu.enable_ether_arm64_blocks(native_fallback);
  Asm a;
  if (search) {
    a.cmp_memory(rax, rsi, 0);
    a.lea(rsi, rsi, 8);
    a.jcc_back(5);
    for (unsigned i = 0; i <= remaining; ++i) cpu.write64(kLarge + i * 8, i == remaining ? 13 : 0);
  } else {
    a.store(8, rsi, Asm::none, 0, 0, rax);
    a.ri(0, rsi, 8);
    a.dec(rcx);
    a.jcc_back(5);
  }
  const auto program = finish(a);
  cpu.memory.write_block(kCode, program.code.data(), program.code.size());
  prepare(cpu, remaining);
  const auto ref_start = cpu.instructions;
  while (!cpu.halted && !cpu.fault && cpu.instructions - ref_start < 128) cpu.step();
  const auto reference = capture(cpu, ref_start);
  require(reference.halted && reference.steps == (remaining + 1) * program.count + 1, "scalar reference failed");

  constexpr unsigned repeats = 512, batches = 18;
  std::array<std::vector<std::uint64_t>, 3> elapsed;
  std::array<std::uint64_t, 3> answers{}, translated{};
  for (unsigned batch = 0; batch <= batches; ++batch) {
    for (unsigned variant = 0; variant < 3; ++variant) {
      const auto choice = (batch + variant) % 3;
      benchmark_minimum = choice + 2;
      const auto native_before = cpu.ether_arm64_stats().steps;
      const auto start = std::chrono::steady_clock::now();
      for (unsigned n = 0; n < repeats; ++n) {
        prepare(cpu, remaining);
        const auto baseline = cpu.instructions;
        // Keep exactly one decision per invocation, after the first actual backedge.
        for (unsigned i = 0; i < program.count; ++i) cpu.step();
        const auto resolved = cpu.try_memory_law_batch(1024);
        while (!cpu.halted && !cpu.fault && cpu.instructions - baseline < reference.steps) {
          const auto grant = unsigned(reference.steps - (cpu.instructions - baseline));
          if (native_fallback && cpu.try_ether_arm64_block(grant)) continue;
          cpu.step();
        }
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
        cpu.materialize_ether_flags();
#endif
        require(capture(cpu, baseline) == reference, "threshold changed guest registers, flags, RIP or steps");
        if (!search) require(cpu.read64(kLarge + remaining * 8) == 13, "fill lost its last word");
        if (batch) answers[choice] += resolved != 0;
      }
      if (batch) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        elapsed[choice].push_back(ns / repeats);
        translated[choice] += cpu.ether_arm64_stats().steps - native_before;
      }
    }
  }
  for (unsigned v = 0; v < 3; ++v) {
    auto& times = elapsed[v];
    std::sort(times.begin(), times.end());
    std::cout << "SHORT_LOOP_BENCH case=" << (search ? "search" : "fill") << " remaining=" << remaining
              << " minimum=" << v + 2 << " fallback=" << (native_fallback ? "arm64_or_scalar" : "scalar")
              << " samples=" << batches * repeats << " accepted=" << answers[v]
              << " translated_fallback_steps=" << translated[v] << " median_ns=" << (times[8] + times[9]) / 2
              << " p10_ns=" << times[1] << " p90_ns=" << times[16] << '\n';
  }
}
}  // namespace

int main() {
  for (bool search : {false, true}) {
    for (unsigned remaining : {1, 2, 3, 4}) {
      bench_case(search, remaining, false);
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
      bench_case(search, remaining, true);
#endif
    }
  }
}
