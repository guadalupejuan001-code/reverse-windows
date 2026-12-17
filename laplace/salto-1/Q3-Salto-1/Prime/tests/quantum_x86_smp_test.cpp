// Reuse the guest GDT, page tables and INIT/SIPI startup for 16 x86-64 CPUs.
#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
#undef LAPLACE_BOARD_FIXTURE_ONLY

namespace quantum_smp {
using namespace joint_test;
using Stats = cosmic_pc::quantum_x86::Stats;
using cosmic_pc::StepResult;
static_assert(N == 16);
constexpr B guest[] = {
    0x48,0x11,0xd0,   // ADC RAX,RDX
    0x48,0x29,0xd8,   // SUB RAX,RBX
    0xf4};            // HLT

// Sum each field independently. Check after each processor, when the counts
// differ across CPUs, to catch omissions and duplicated contributions.
Stats audit(const Fixture& f, bool enabled) {
  Stats sum{};
  for (const auto* c : f.cpu) {
    require(c->quantum_x86_enabled() == enabled, "per-processor quantum switch");
    const auto& s = c->quantum_x86_stats();
    sum.alu_calls += s.alu_calls;
    sum.alu_input_sites += s.alu_input_sites;
    sum.phase_flips += s.phase_flips;
    sum.fallbacks += s.fallbacks;
    for (unsigned op = 0; op < 8; ++op) sum.operations[op] += s.operations[op];
  }
  const auto total = f.board->quantum_x86_totals();
  require(total.alu_calls == sum.alu_calls && total.alu_input_sites == sum.alu_input_sites &&
          total.phase_flips == sum.phase_flips && total.fallbacks == sum.fallbacks &&
          total.operations == sum.operations, "board counters differ from vCPU sum");
  return sum;
}

void run(Fixture& f) {
  require(f.board->processors_started() == N, "incomplete SMP startup");
  std::array<Record,N> reference{};
  std::array<U,N> adc_flags{};
  Stats initial{};
  for (unsigned pass = 0; pass < 3; ++pass) {
    const bool enabled = pass == 1;
    f.board->enable_quantum_x86(enabled);
    const auto before = audit(f, enabled);
    if (!pass) initial = before;
    f.setup(guest, 1, 0, false);
    // Step the three instructions directly at a quiescent board boundary.
    // This explicitly tests the scalar decode and ALU on every AP and BSP.
    for (unsigned id = 0; id < N; ++id) {
      auto& c = *f.cpu[id];
      require(c.apic_id() == id, "incorrect vCPU identity");
      const auto old = c.quantum_x86_stats();
      const U a = (id & 2) ? UINT64_MAX - id : U(INT64_MAX) - id;
      const U b = 3 * id + 1, d = 5 * id + 2;
      const U sum = a + b + (id & 1);
      c.regs[Cpu::EAX] = a;
      c.regs[Cpu::EDX] = b;
      c.regs[Cpu::EBX] = d;
      auto expected = c.regs;
      expected[Cpu::EAX] = sum - d;
      require(c.step() == StepResult::Executed && c.regs[Cpu::EAX] == sum &&
              c.flag(Cpu::CF) == bool(id & 2), "ADC result or carry");
      if (!pass) adc_flags[id] = c.eflags;
      else require(c.eflags == adc_flags[id], "different flags after ADC");
      require(c.step() == StepResult::Executed && c.step() == StepResult::Halted &&
              !c.fault, "SUB or HLT failed");
      const auto r = f.record(id);
      require(r.halted && r.rip == head + sizeof guest && r.steps == 3 &&
              r.regs == expected, "independent guest result");
      if (!pass) reference[id] = r;
      else {
        const auto& ref = reference[id];
        require(r.flags == ref.flags && r.regs == ref.regs && r.steps == ref.steps &&
                r.rip == ref.rip, "mode switch changed observable state");
      }
      const auto& s = c.quantum_x86_stats();
      require(s.alu_calls - old.alu_calls == (enabled ? 2U : 0U) &&
              s.alu_input_sites - old.alu_input_sites == (enabled ? 256U : 0U) &&
              s.operations[2] - old.operations[2] == unsigned(enabled) &&
              s.operations[5] - old.operations[5] == unsigned(enabled) &&
              (enabled ? s.phase_flips > old.phase_flips : s.phase_flips == old.phase_flips) &&
              s.fallbacks == old.fallbacks, "incorrect per-processor simulator work");
      const auto partial = audit(f, enabled);
      require(partial.alu_calls - before.alu_calls == (enabled ? 2 * (id + 1) : 0),
              "work leaked across CPUs");
    }
  }
  const auto total = audit(f, false);
  require(total.alu_calls - initial.alu_calls == 2 * N &&
          total.alu_input_sites - initial.alu_input_sites == 256 * N &&
          total.fallbacks == initial.fallbacks, "incorrect cumulative totals");
  std::cout << "QUANTUM_X86_SMP_PASS vcpus=" << N << " passes=3 steps=" << N*3*3
            << " alu_calls=" << total.alu_calls - initial.alu_calls
            << " alu_input_sites=" << total.alu_input_sites - initial.alu_input_sites
            << " phase_flips=" << total.phase_flips - initial.phase_flips
            << " fallbacks=0 differences=0\n";
}
} // namespace quantum_smp

int main() {
  try {
    auto fixture = std::make_unique<joint_test::Fixture>(4);
    quantum_smp::run(*fixture);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_SMP_FAIL " << e.what() << '\n';
    return 1;
  }
}
