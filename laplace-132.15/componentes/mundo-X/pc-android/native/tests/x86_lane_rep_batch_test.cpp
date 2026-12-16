// REP STOS and REP MOVS on a RAM lane (no control bus) move a page at a
// time, with the same bytes and registers as element by element, and only
// over pages the lane may write. A page that is not the lane's stays with the
// scalar path, which asks for the bus.
#include "../pc_machine.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::LaneEscalation;
using cosmic_pc::MemoryFabric;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

static_assert(MemoryFabric::kUsesStateRam, "RAM lanes require the same EtherStateRam backend as Prime");
unsigned checks = 0;
void check(bool ok, const char* reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

constexpr std::uint64_t kCode = 0xa000, kTarget = 0x60000, kSource = 0x70000, kFresh = 0x90000;
constexpr std::uint64_t kBytes = 2 * MemoryFabric::kPageSize + 300;

void boot(PcMachine& machine) {
  machine.boot_long_mode_demo();
  machine.run(4000);
  auto& cpu = machine.cpu;
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  machine.enable_boot_acceleration();
  // Dense, private, dirty pages: what a lane may write.
  std::vector<std::uint8_t> seed(4 * MemoryFabric::kPageSize);
  for (const auto base : {kTarget, kSource}) {
    // A no-op MOVSB must fail the byte comparison.
    for (std::size_t i = 0; i < seed.size(); ++i)
      seed[i] = std::uint8_t(i * 7 + (base == kSource ? 97 : 3));
    cpu.memory.write_block(base, seed.data(), seed.size());
    for (std::uint64_t page = 0; page < 4; ++page)
      check(cpu.memory.promote_lane_page(base + page * MemoryFabric::kPageSize),
            "fixture page is not lane-writable");
  }
}

std::uint64_t value = 0x5a;

void start(Cpu& cpu, std::uint8_t opcode, std::uint64_t destination) {
  const std::array<std::uint8_t, 3> code{0xf3, opcode, 0xf4};  // REP STOSB/MOVSB; HLT
  cpu.memory.write_block(kCode, code.data(), code.size());
  cpu.eip = kCode;
  cpu.regs[Cpu::EDI] = destination;
  cpu.regs[Cpu::ESI] = kSource;
  cpu.regs[Cpu::ECX] = kBytes;
  cpu.regs[Cpu::EAX] = value;
  cpu.eflags = 2;
}

std::vector<std::uint8_t> bytes(Cpu& cpu, std::uint64_t address) {
  std::vector<std::uint8_t> out(kBytes + 64);
  cpu.memory.read_block(address - 32, out.data(), out.size());
  return out;
}

void compare(std::uint8_t opcode, bool backward = false, unsigned budget = 1U << 16) {
  PcMachine lane_machine, scalar_machine;
  boot(lane_machine);
  boot(scalar_machine);
  auto& lane_cpu = lane_machine.cpu;
  auto& scalar = scalar_machine.cpu;
  start(lane_cpu, opcode, kTarget);
  start(scalar, opcode, kTarget);
  if (backward) {
    for (auto* cpu : {&lane_cpu, &scalar}) {
      cpu->regs[Cpu::EDI] += kBytes - 1;
      cpu->regs[Cpu::ESI] += kBytes - 1;
      cpu->set_flag(Cpu::DF, true);
    }
  }
  while (scalar.regs[Cpu::ECX]) check(scalar.step() == StepResult::Executed, "scalar REP faulted");

  unsigned batches = 0, elements = 0;
  {
    const Cpu::RamLane lane(lane_cpu);
    for (unsigned guard = 0; lane_cpu.regs[Cpu::ECX] && guard < 100000; ++guard) {
      if (lane_cpu.rep_batch_candidate()) {
        if (const auto done = lane_cpu.try_rep_batch(budget)) {
          check(done <= budget && lane_cpu.last_rep_batch_bytes() == done, "batch exceeded its grant");
          ++batches;
          elements += done;
          continue;
        }
      }
      check(lane_cpu.step() == StepResult::Executed, "lane REP step faulted");
    }
  }
  check(lane_cpu.regs[Cpu::ECX] == 0 && batches >= 3 && elements > kBytes - 16,
        "the lane did not move the REP string a page at a time");
  check(bytes(lane_cpu, kTarget) == bytes(scalar, kTarget), "a lane batch wrote other bytes");
  check(lane_cpu.regs == scalar.regs && lane_cpu.eflags == scalar.eflags && lane_cpu.eip == scalar.eip,
        "a lane batch left other registers");
  check(lane_cpu.instructions == scalar.instructions, "a lane batch retired the wrong number of steps");
}

void refused_page_needs_bus(bool watched) {
  PcMachine machine;
  boot(machine);
  auto& cpu = machine.cpu;
  // Decode REP on the last byte of the previous page. The very next byte
  // belongs to an implicit page, or to a dense page with a page-table watch.
  const auto destination = watched ? kTarget + MemoryFabric::kPageSize : kFresh;
  start(cpu, 0xaa, destination - 1);
  check(cpu.step() == StepResult::Executed && cpu.rep_batch_candidate() &&
        cpu.regs[Cpu::EDI] == destination, "did not reach the page boundary");
  if (watched) cpu.memory.watch_page_table(destination);
  const auto before = bytes(cpu, destination);
  const auto regs = cpu.regs;
  const auto ip = cpu.eip;
  const auto steps = cpu.instructions;
  const auto reason = unsigned(Cpu::RepRefusal::Lane);
  const auto refusals = cpu.rep_refusals()[reason];
  bool escalated = false;
  {
    const Cpu::RamLane lane(cpu);
    // A short grant avoids the separate restriction on full-page stores.
    check(!cpu.try_rep_batch(127), "a batch wrote a page requiring the bus");
    check(cpu.rep_refusals()[reason] == refusals + 1, "missing lane refusal");
    try {
      cpu.step();
    } catch (const LaneEscalation&) {
      escalated = true;
    }
  }
  check(escalated, "the scalar retry did not request the bus");
  check(cpu.regs == regs && cpu.eip == ip && cpu.instructions == steps && !cpu.fault,
        "a refused operation changed guest state");
  check(bytes(cpu, destination) == before, "a refused operation modified RAM");
  if (watched) check(cpu.memory.page_table_watched(destination), "lane dropped the page-table watch");
  check(cpu.step() == StepResult::Executed && cpu.regs[Cpu::EDI] == destination + 1 &&
        cpu.regs[Cpu::ECX] == regs[Cpu::ECX] - 1 && cpu.memory.read_byte(destination) == value,
        "the bus did not replay exactly one element");
}
}  // namespace

int main() {
  try {
    compare(0xaa);  // REP STOSB
    value = 0;      // zero: a lane writes the bytes (no fill, which needs the bus)
    compare(0xaa);
    value = 0x5a;
    compare(0xa4);  // REP MOVSB
    compare(0xa4, true, 127);  // backwards with a short scheduler grant
    refused_page_needs_bus(false);
    refused_page_needs_bus(true);
    std::cout << "X86_LANE_REP_BATCH_PASS checks=" << checks << "\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "X86_LANE_REP_BATCH_FAIL " << error.what() << "\n";
    return 1;
  }
}
