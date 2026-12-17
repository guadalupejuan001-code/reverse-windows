// Two modes of the same binary. The clock covers only guest execution
// from the first instruction to HLT. A fresh VM is used for each sample.
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using Word = std::uint64_t;
using Clock = std::chrono::steady_clock;
using Byte = std::uint8_t;
constexpr Word entry = 0x40000;
constexpr unsigned pairs = 9, rounds = 32768, steps = rounds * 6 + 1;
constexpr Byte mixed[] = {
    0x48,0x01,0xd0,       // ADD RAX,RDX
    0x48,0x11,0xc3,       // ADC RBX,RAX
    0x48,0x31,0xda,       // XOR RDX,RBX
    0x48,0x83,0xe9,1,     // SUB RCX,1
    0x48,0x83,0xf9,0,     // CMP RCX,0
    0x75,0xed,0xf4};      // JNZ -19, HLT
constexpr Byte rotate[] = {
    0x48,0x31,0xd8,       // XOR RAX,RBX
    0x48,0xc1,0xc0,13,    // ROL RAX,13
    0x48,0x31,0xc3,       // XOR RBX,RAX
    0x48,0xc1,0xc3,29,    // ROL RBX,29
    0x48,0x83,0xe9,1,     // SUB RCX,1
    0x75,0xec,0xf4};      // JNZ -20, HLT

void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

struct Sample {
  std::array<Word,16> regs;
  Word rip, flags, retired, cycles, ns, alu, loops, projected, carry;
};

void verify(const std::array<Word,16>& input, const Cpu& c, bool accelerated) {
  auto expected = input;
  auto& a = expected[Cpu::EAX];
  auto& b = expected[Cpu::EBX];
  auto& d = expected[Cpu::EDX];
  for (unsigned n = 0; n < rounds; ++n) {
    if (accelerated) {
      a ^= b; a = (a << 13) | (a >> 51);
      b ^= a; b = (b << 29) | (b >> 35);
    } else {
      const Word prior = a;
      a += d;
      b += a + Word(a < prior);
      d ^= b;
    }
  }
  expected[Cpu::ECX] = 0;
  check(c.regs == expected && c.eflags == 0x46, "independent result check failed");
}

Sample measure(unsigned mode, bool enabled, unsigned seed) {
  const bool accelerated=mode!=0, rotation=mode==1;
  auto m = std::make_unique<PcMachine>(4U << 20);
  auto& c = m->cpu;
  c.enable_quantum_x86(false);
  m->boot_long_mode_demo();
  m->run(4000);
  check(c.is_long_mode() && c.halted && !c.fault, "long-mode startup");
  c.enable_page_translation_cache();
  c.enable_ether_arm64_blocks(false);
  if (accelerated) {
    m->enable_boot_acceleration();
    c.set_law_composer(true);
    c.set_composer_first(true);
    c.enable_laplace_circuit(true);
    c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    check(c.laplace_connected(), "Laplace inactive");
  }
  const unsigned length = rotation ? sizeof rotate : sizeof mixed;
  c.memory.write_block(entry, rotation ? rotate : mixed, length);
  c.eip = entry;
  c.eflags = 2;
  c.halted = false;
  c.regs[Cpu::ECX] = rounds;
  c.regs[Cpu::EAX] = 0x89cbb55c387de7a3ULL * (seed + 1);
  c.regs[Cpu::EBX] = 0xff8357e94bb65c13ULL ^ seed;
  c.regs[Cpu::EDX] = 0x929857c1277c5b8cULL + seed;
  c.enable_quantum_x86(enabled);
  const auto input = c.regs;
  const auto start = c.instructions;
  const auto cycles = c.clock_cycles();
  const auto projected = c.state_vector_interpreter_stats().projected_steps;
  const auto prev = c.quantum_x86_stats();
  const auto t0 = Clock::now();
  if (accelerated) {
    // Equal grants for both modes, each holding 8192 complete iterations.
    // Stay under PcMachine::kDefaultRunSteps, with HLT in its own final call.
    constexpr unsigned grant = 6 * 8192;
    static_assert(grant < PcMachine::kDefaultRunSteps);
    while (!c.fault && !c.halted && c.instructions - start < steps) {
      const auto before = c.instructions;
      m->run(std::min(grant, steps - unsigned(before - start)));
      check(c.instructions > before, "accelerated dispatch made no progress");
    }
  } else {
    for (unsigned n = 0; n < steps; ++n)
      if (c.step() != cosmic_pc::StepResult::Executed) break;
  }
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
  const auto& stats = c.quantum_x86_stats();
  const Word calls = stats.alu_calls - prev.alu_calls;
  const Word loops = stats.loop_steps - prev.loop_steps;
  check(ns > 0 && c.halted && !c.fault && c.instructions - start == steps &&
        c.eip == entry + length, "unexpected retirement or termination");
  check(stats.fallbacks == prev.fallbacks, "quantum fallback");
#if defined(REVERSE_BENCH_Q1)
  const Word carry=0;
#else
  const Word carry=stats.carry_steps-prev.carry_steps;
  if(mode==2 && enabled) {
    check(carry>0 && carry<steps && carry%6==0 && !loops && calls==5*rounds-2*(carry/6),
          "missing carry batch or incorrect accounting");
  }
#endif
  if (!enabled) check(!calls && !loops && !carry, "disabled mode performed simulator work");
  else if (rotation) check(loops > 0 && loops < steps, "quantum projection missing");
  else if(!accelerated) check(calls == 5 * rounds && !loops, "unexpected scalar quantum work");
  verify(input, c, rotation);
  return {c.regs, c.eip, c.eflags, c.instructions - start, c.clock_cycles() - cycles,
          Word(ns), calls, loops, c.state_vector_interpreter_stats().projected_steps - projected,carry};
}

void compare(const Sample& a, const Sample& b) {
  check(a.regs == b.regs && a.rip == b.rip && a.flags == b.flags &&
        a.retired == b.retired && a.cycles == b.cycles, "mode-dependent guest state");
}

template<class T> T median(std::array<T,pairs> values) {
  std::sort(values.begin(), values.end());
  return values[pairs / 2];
}

void run(unsigned mode) {
  const char* name = mode==1 ? "machine_xor_rol" : mode==0?"step_mixed":"machine_mixed";
  std::array<Word,pairs> off{}, on{};
  std::array<double,pairs> ratio{};
  unsigned faster = 0;
  // One untimed-in-the-summary pair warms the host and validates both paths.
  for (unsigned k = 0; k <= pairs; ++k) {
    const bool on_first = k % 2 == 0;
    const auto first = measure(mode, on_first, k);
    const auto second = measure(mode, !on_first, k);
    const auto& a = on_first ? second : first;
    const auto& b = on_first ? first : second;
    compare(a, b);
    if (!k) continue;
    off[k-1] = a.ns;
    on[k-1] = b.ns;
    ratio[k-1] = double(a.ns) / b.ns;
    faster += b.ns < a.ns;
    std::cout << "PAIR workload=" << name << " pair=" << k
              << " first=" << (on_first ? "on" : "off") << " steps=" << a.retired
              << " off_ns=" << a.ns << " on_ns=" << b.ns
              << " off_alu_calls=" << a.alu << " on_alu_calls=" << b.alu
              << " off_loop_steps=" << a.loops << " on_loop_steps=" << b.loops
              << " off_vector_projected=" << a.projected << " on_vector_projected=" << b.projected
              << " on_carry_steps=" << b.carry << " equal=1\n";
  }
  std::cout << "MEDIAN workload=" << name << " pairs=" << pairs << " steps=" << steps
            << " off_ns=" << median(off) << " on_ns=" << median(on)
            << " paired_off_over_on=" << std::setprecision(8) << median(ratio)
            << " on_faster=" << faster << " differences=0\n" << std::flush;
}
} // namespace

int main() {
  try {
    run(0);
    run(1);
    run(2);
    std::cout << "QUANTUM_X86_BENCH_PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_BENCH_FAIL " << e.what() << '\n';
    return 1;
  }
}
