#include "experiments/jit-retirement-cost/fixtures.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <numeric>

namespace {
using namespace jit_cost;
using cosmic_pc::StepResult;
namespace rt = cosmic_pc::retirement;
using Reason = rt::ScalarFallback;
using Page = cosmic_pc::MemoryFabric;
constexpr auto boundary = code + Page::kPageSize;

std::unique_ptr<PcMachine> prepare(bool use_native, std::uint64_t rip,
                                   const std::array<std::uint8_t, 16>& guest) {
  auto machine = std::make_unique<PcMachine>(8ULL << 20);
  auto& cpu = machine->cpu;
  cpu.memory.configure_seeded_field(0x5eed, 1 << 20, true);
  machine->boot_long_mode_demo();
  machine->run(4000);
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks(use_native);
  cpu.memory.write_block(rip, guest.data(), guest.size());
  cpu.regs.fill(0);
  cpu.regs[Cpu::ESP] = stack;
  cpu.eip = rip;
  cpu.eflags = 2;
  cpu.reset_boot_family_counters();
  return machine;
}

void differential(unsigned first_page_bytes, bool change_suffix) {
  std::array<std::uint8_t, 16> guest{};
  std::fill_n(guest.begin(), 10, 0x2e);  // CS prefixes before CALL rel32.
  guest[10] = 0xe8;
  guest[11] = 2;
  guest[15] = 0xf4;
  const auto rip = boundary - first_page_bytes;
  auto fast = prepare(true, rip, guest);
  auto slow = prepare(false, rip, guest);
  auto& cpu = fast->cpu;
  auto& reference = slow->cpu;
  check(cpu.try_ether_arm64_block(64) == 0, "unexpected native CALL");
  if (change_suffix) {
    cpu.memory.write_byte(rip + 11, 3);
    reference.memory.write_byte(rip + 11, 3);
  }
  check(cpu.step() == StepResult::Executed && reference.step() == StepResult::Executed,
        "15-byte CALL must retire");
  check(cpu.eip == rip + 15 + (change_suffix ? 3 : 2) && cpu.eip == reference.eip &&
        cpu.regs == reference.regs && cpu.eflags == reference.eflags &&
        cpu.instructions == reference.instructions && cpu.clock_cycles() == reference.clock_cycles() &&
        cpu.read64(stack - 8) == reference.read64(stack - 8), "15-byte CALL state changed");

  const auto decoded = cosmic_pc::ether_arm64::decode_jit(guest.data(), first_page_bytes, rip, true, true);
  check(decoded.count == 0, "expected a rejected dispatch or boundary");
  const auto expected = first_page_bytes == 14 || change_suffix ? Reason::ChangedEvidence
      : decoded.rejected ? Reason::UnreadForm : Reason::DispatchBoundary;
  const auto& causes = cpu.scalar_fallbacks().by_family[rt::scalar_probe_row(rt::Family::Control)];
  check(std::accumulate(causes.begin(), causes.end(), std::uint64_t{}) == 1 && causes[unsigned(expected)] == 1,
        "wrong scalar reason at the instruction or code-page boundary");
}
}

int main() try {
  check(Cpu::ether_arm64_host(), "native AArch64 required");
  differential(15, false);
  differential(15, true);
  differential(14, false);
  std::cout << "SCALAR_PREFIX_BOUNDARY_PASS cases=3\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
