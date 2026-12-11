#include "experiments/jit-retirement-cost/fixtures.hpp"

#include <chrono>
#include <iostream>
#include <memory>
#include <numeric>
#include <string_view>

namespace {
using namespace jit_cost;
using cosmic_pc::StepResult;
using Clock = std::chrono::steady_clock;
const Workload prefixed_adc{"prefixed_adc",
    {0x89, 0xc8, 0x89, 0xd3, 0x83, 0xd1, 7, 0xeb, 0xf7}, 4, false};
const Workload prefixed_call{"prefixed_call",
    {0x89, 0xc8, 0x89, 0xd3, 0xe8, 2, 0, 0, 0, 0xf4, 0xf4, 0xc3}, 4, false};

std::unique_ptr<PcMachine> prepare(bool native) {
  auto machine = std::make_unique<PcMachine>(8ULL << 20);
  auto& cpu = machine->cpu;
  cpu.memory.configure_seeded_field(0x5eed, 1 << 20, true);
  machine->boot_long_mode_demo();
  machine->run(4000);
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long64 fixture failed");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks(native);
  machine->enable_boot_acceleration();
  cpu.regs.fill(0);
  cpu.regs[Cpu::ESP] = stack;
  cpu.write64(stack - 8, 0);
  cpu.eflags = 2;
  return machine;
}

void run(const Workload& workload, unsigned iterations) {
  auto machine = prepare(true);
  auto& cpu = machine->cpu;
  cpu.memory.write_block(code, workload.bytes.data(), workload.bytes.size());
  for (unsigned i = 0; i < 64; ++i) {
    cpu.eip = code;
    machine->run(workload.steps);
  }
  const auto start_steps = cpu.instructions;
  const auto start_clock = cpu.clock_cycles();
  const auto start_native = cpu.ether_arm64_stats();
  const auto start_time = Clock::now();
  for (unsigned i = 0; i < iterations; ++i) {
    cpu.eip = code;
    machine->run(workload.steps);
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_time).count();
  cpu.materialize_ether_flags();
  const auto& end = cpu.ether_arm64_stats();
  check(!cpu.fault && !cpu.halted && cpu.instructions - start_steps == std::uint64_t(iterations) * workload.steps
      && cpu.clock_cycles() - start_clock == cpu.instructions - start_steps, "retirement or guest clock changed");
  check(!Cpu::ether_arm64_host() || end.steps - start_native.steps == 2ULL * iterations,
        "the translated prefix must retire before the scalar instruction");
  std::cout << "{\"fixture\":\"" << workload.name << "\",\"ns\":" << elapsed << ",\"state\":["
            << cpu.instructions - start_steps << ',' << cpu.clock_cycles() - start_clock << ','
            << cpu.eip << ',' << cpu.eflags << ',' << cpu.read64(stack - 8);
  for (const auto value : cpu.regs) std::cout << ',' << value;
  std::cout << "],\"routes\":[" << end.steps - start_native.steps << ',' << end.hits - start_native.hits
            << ',' << end.blocks - start_native.blocks << "]}\n";
}

#if HAVE_GENERATIONS
void causal_proof() {
  namespace rt = cosmic_pc::retirement;
  using Reason = rt::ScalarFallback;
  const auto attempt = [](bool dispatch_next) {
    auto machine = prepare(true);
    auto reference = prepare(false);
    auto& cpu = machine->cpu;
    auto& peer = reference->cpu;
    for (auto* c : {&cpu, &peer}) {
      c->memory.write_block(code, prefixed_adc.bytes.data(), prefixed_adc.bytes.size());
      c->eip = code;
      c->reset_boot_family_counters();
    }
    check(cpu.try_ether_arm64_block(8) == 2 && cpu.eip == code + 4, "did not reach continuation probe");
    if (dispatch_next) check(cpu.try_ether_arm64_block(8) == 0, "ordinary scalar decline missing");
    check(cpu.step() == StepResult::Executed, "ADC did not retire");
    for (unsigned i = 0; i < 3; ++i) check(peer.step() == StepResult::Executed, "reference ADC failed");
    cpu.materialize_ether_flags();
    check(cpu.regs == peer.regs && cpu.eflags == peer.eflags && cpu.eip == peer.eip
          && cpu.instructions == peer.instructions && cpu.clock_cycles() == peer.clock_cycles(), "wrong final ADC state");
    const auto& causes = cpu.scalar_fallbacks().by_family[rt::scalar_probe_row(rt::Family::Arithmetic)];
    check(std::accumulate(causes.begin(), causes.end(), std::uint64_t{}) == 1
          && causes[unsigned(dispatch_next ? Reason::UnreadForm : Reason::NoOrdinaryAttempt)] == 1,
          "continuation rejection changed scalar provenance");
  };
  attempt(false);
  attempt(true);
}
#endif
}

int main(int argc, char** argv) {
  try {
    check(argc == 3, "expected iteration count and paired trial");
    const auto iterations = unsigned(std::stoul(argv[1]));
    const bool flip = std::string_view(argv[2]) == "1";
#if HAVE_GENERATIONS
    if (Cpu::ether_arm64_host()) causal_proof();
#endif
    run(flip ? prefixed_call : prefixed_adc, iterations);
    run(flip ? prefixed_adc : prefixed_call, iterations);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
