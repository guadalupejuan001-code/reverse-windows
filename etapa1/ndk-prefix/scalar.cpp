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

enum class Dispatch { Machine, Negative, Grant, Scalar };

const char* name(Dispatch dispatch) {
  switch (dispatch) {
    case Dispatch::Machine: return "machine";
    case Dispatch::Negative: return "negative";
    case Dispatch::Grant: return "short_grant";
    case Dispatch::Scalar: return "scalar";
  }
  throw std::logic_error("unknown dispatch");
}

void time_dispatch(Dispatch dispatch, unsigned iterations) {
  auto machine = std::make_unique<PcMachine>(8ULL << 20);
  auto& cpu = machine->cpu;
  cpu.memory.configure_seeded_field(0x5eed, 1 << 20, true);
  machine->boot_long_mode_demo();
  machine->run(4000);
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long64 fixture failed");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks();
  machine->enable_boot_acceleration();
  cpu.regs.fill(0);
  cpu.regs[Cpu::ESP] = stack;
  cpu.write64(stack - 8, 0);
  cpu.eflags = 2;
  cpu.memory.write_block(code, boundaries.bytes.data(), boundaries.bytes.size());

  const auto execute = [&] {
    cpu.eip = code;
    if (dispatch == Dispatch::Machine) {
      machine->run(2);
      return;
    }
    for (unsigned i = 0; i != 2; ++i) {
      if (dispatch == Dispatch::Negative) {
        check(cpu.try_ether_arm64_block(64) == 0, "CALL/RET must stay scalar");
      }
#if HAVE_GENERATIONS
      if (dispatch == Dispatch::Grant) cpu.note_short_ether_grant();
#endif
      check(cpu.step() == StepResult::Executed, "scalar instruction did not retire");
    }
  };
  for (unsigned i = 0; i < 32; ++i) execute();
  const auto prior = cpu.scalar_families();
  const auto before = cpu.instructions;
  const auto clock = cpu.clock_cycles();
  const auto jit = cpu.ether_arm64_stats();
  const auto start = Clock::now();
  for (unsigned i = 0; i < iterations; ++i) execute();
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  const auto final = cpu.scalar_families();
  check(!cpu.fault && !cpu.halted && cpu.instructions - before == 2ULL * iterations &&
        cpu.clock_cycles() - clock == 2ULL * iterations && cpu.ether_arm64_stats().steps == jit.steps,
        "wrong retirement, clock or route");
  std::cout << "{\"fixture\":\"" << name(dispatch) << "\",\"ns\":" << ns << ",\"state\":["
            << cpu.eip << ',' << cpu.eflags << ',' << cpu.read64(stack - 8) << ','
            << cpu.instructions - before << ',' << cpu.clock_cycles() - clock;
  for (const auto value : cpu.regs) std::cout << ',' << value;
  for (std::size_t i = 0; i < final.size(); ++i) std::cout << ',' << final[i] - prior[i];
  std::cout << "],\"jit_version_hits\":" << cpu.ether_arm64_stats().code_version_hits - jit.code_version_hits
            << ",\"jit_translated\":" << cpu.ether_arm64_stats().translated - jit.translated << "}\n";
}
}

int main(int argc, char** argv) try {
  check(argc == 4, "expected iterations, parity and experimental control");
  const auto iterations = unsigned(std::stoul(argv[1]));
  const bool reverse = std::string_view(argv[2]) == "1";
  const auto control = unsigned(std::stoul(argv[3]));
  check(iterations > 0 && control <= 3, "invalid benchmark argument");
#if FALLBACK_COST_PROBE
  Cpu::fallback_cost_control = control;
#else
  check(control == 0, "only the probe build contains experimental controls");
#endif
  const std::array modes{Dispatch::Machine, Dispatch::Negative, Dispatch::Grant, Dispatch::Scalar};
  for (std::size_t i = 0; i < modes.size(); ++i) time_dispatch(modes[reverse ? modes.size() - 1 - i : i], iterations);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
