// Laplace 10 and time, on the real motherboard.
//
// A processor runs a long counting loop with interrupts enabled while its
// local APIC timer fires periodically; afterwards it reads its clock.
//
// 1. Board clock driven by retired instructions (no host clock): with the
//    law, without it, and one instruction at a time, every timer interrupt
//    must arrive at the same point of the loop, the same number of times, and
//    the clock must read the same at the end. Laplace writes no clock: the
//    time comes out of what it retires, and its grant ends at the next event.
//
// 2. Board clock fed by the host clock and limited by the work clock, as in
//    the app. There guest time follows the host, never ahead of the retired
//    work. The instructions Laplace answers must count as work exactly once,
//    guest time must never exceed host time nor the work paid for, and the
//    clock must keep moving forward.
#include "c06_motherboard.hpp"
#include "pc_machine.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;

constexpr std::uint64_t kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint64_t kCode = 0xa000, kHandler = 0xc000, kIdt = 0xd000, kStack = 0x19000;
constexpr std::uint64_t kCount = 0x9000, kClock = 0x9008, kSeen = 0x9100;
constexpr std::uint32_t kVector = 0x42, kPeriodic = 1U << 17;
constexpr std::uint64_t kRounds = 200000;  // three instructions each
unsigned checks = 0;

void require(bool ok, const std::string& reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

enum class Mode { Law, WithoutLaw, SingleSteps };

struct Outcome {
  std::uint64_t interrupts = 0, clock = 0, steps = 0, rax = 0, answered = 0, answered_steps = 0;
  std::array<std::uint64_t, 16> seen{};  // the loop counter at each of the first interrupts
  PcMotherboardC06::WorkClockStats work{};
  bool operator==(const Outcome& other) const {
    return interrupts == other.interrupts && clock == other.clock && steps == other.steps && rax == other.rax &&
        seen == other.seen;
  }
};

Outcome run(Mode mode, std::uint32_t timer_count, bool host_clock) {
  PcMachine pc(16U << 20);
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& cpu = pc.cpu;
  require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
  PcMotherboardC06 board(pc, nullptr, reverse_windows::AtapiCdrom::Reader{}, 0, std::filesystem::path{}, nullptr,
                         cosmic_pc::CpuTopology{1, 1});
  if (mode != Mode::SingleSteps) pc.enable_boot_acceleration();
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks();
  board.set_evolution_law(mode == Mode::Law);
  auto host = PcMachine::RunClock::time_point{} + std::chrono::seconds(1);
  if (host_clock) {
    // The board's clock runs while the board runs: every look at the host clock finds it later.
    board.enable_active_clock([&host] {
      const auto observed = host;
      host += std::chrono::microseconds(20);
      return observed;
    });
    board.enable_work_clock(32'000'000);
  }

  // The local APIC behind a large page, an interrupt gate, and the guest.
  cpu.write64(0x2000 + 3 * 8, 0x6003);
  cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
  cpu.idtr = {0xfff, kIdt};
  cpu.write64(kIdt + kVector * 16, kHandler | (0x18ULL << 16) | (0x8eULL << 40));
  cpu.write64(kIdt + kVector * 16 + 8, 0);
  const std::uint8_t handler[] = {
      0x53,                                            // push rbx
      0x48,0x8b,0x1c,0x25,0x00,0x90,0x00,0x00,         // mov rbx,[9000h]
      0x48,0x83,0xfb,0x10, 0x73,0x08,                  // cmp rbx,16; jae past the record
      0x48,0x89,0x04,0xdd,0x00,0x91,0x00,0x00,         // mov [9100h+rbx*8],rax
      0x48,0xff,0xc3,                                  // inc rbx
      0x48,0x89,0x1c,0x25,0x00,0x90,0x00,0x00,         // mov [9000h],rbx
      0xbb,0xb0,0x00,0xe0,0xfe,                        // mov ebx,0FEE000B0h
      0xc7,0x03,0x00,0x00,0x00,0x00,                   // mov dword [rbx],0   (end of interrupt)
      0x5b, 0x48,0xcf};                                // pop rbx; iretq
  const std::uint8_t guest[] = {
      0xfb,                                            // sti
      0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc1, 0x72,0xf7,  // add rax,40h; cmp rax,rcx; jb
      0x0f,0x31, 0x48,0xc1,0xe2,0x20, 0x48,0x09,0xd0,  // rdtsc; shl rdx,32; or rax,rdx
      0x48,0x89,0x04,0x25,0x08,0x90,0x00,0x00,         // mov [9008h],rax
      0xfa, 0xf4};                                     // cli; hlt
  cpu.memory.write_block(kHandler, handler, sizeof(handler));
  cpu.memory.write_block(kCode, guest, sizeof(guest));
  for (std::uint64_t at = kCount; at < kSeen + 16 * 8; at += 8) cpu.write64(at, 0);

  cpu.write32(kLapic + 0xf0, 0x1ff);
  cpu.write32(kLapic + 0x3e0, 0x0b);  // divide by one
  cpu.write32(kLapic + 0x320, kPeriodic | kVector);
  cpu.write32(kLapic + 0x380, timer_count);

  cpu.eip = kCode;
  cpu.regs[Cpu::ESP] = kStack;
  cpu.regs[Cpu::EAX] = 0x1000;
  cpu.regs[Cpu::ECX] = 0x1000 + 0x40 * kRounds;
  cpu.eflags = 2;
  cpu.halted = false;
  const auto start = board.processor_steps(0);
  for (unsigned slice = 0; slice < 100000 && !(cpu.halted && !cpu.flag(Cpu::IF)); ++slice) {
    require(!cpu.fault && !board.faulted_cpu(), "the guest faulted");
    board.run(20000);
  }
  require(cpu.halted && !cpu.flag(Cpu::IF), "the guest did not reach its HLT");

  Outcome out;
  out.interrupts = cpu.read64(kCount);
  out.clock = cpu.read64(kClock);
  out.steps = board.processor_steps(0) - start;
  out.rax = cpu.regs[Cpu::ECX];
  for (unsigned i = 0; i < out.seen.size(); ++i) out.seen[i] = cpu.read64(kSeen + 8 * i);
  const auto evolved = board.evolution_totals();
  out.answered = evolved.law.compare_exit_batches;
  out.answered_steps = evolved.law.compare_exit_steps;
  out.work = board.work_clock_stats();
  return out;
}

// Instruction-driven clock: the three machines are the same machine.
void exact_time() {
  for (const std::uint32_t timer_count : {40000U, 12345U, 333333U}) {
    const auto law = run(Mode::Law, timer_count, false);
    const auto without = run(Mode::WithoutLaw, timer_count, false);
    const auto stepped = run(Mode::SingleSteps, timer_count, false);
    const auto where = " (timer " + std::to_string(timer_count) + ")";
    require(stepped.answered == 0 && without.answered == 0, "a reference machine used the law" + where);
    require(law.answered > 0 && law.answered_steps * 2 > 3 * kRounds,
            "the law did not answer most of the loop" + where + ": " + std::to_string(law.answered_steps));
    require(stepped.interrupts >= 1, "the timer never fired inside the loop" + where);
    for (const auto* reference : {&without, &stepped}) {
      require(law.interrupts == reference->interrupts,
              "another number of timer interrupts" + where + ": " + std::to_string(law.interrupts) + " against " +
                  std::to_string(reference->interrupts));
      require(law.seen == reference->seen, "a timer interrupt arrived at another point of the loop" + where);
      require(law.steps == reference->steps, "another number of retired instructions" + where);
      require(law.clock == reference->clock,
              "the clock reads differently after the loop" + where + ": " + std::to_string(law.clock) + " against " +
                  std::to_string(reference->clock));
      require(law == *reference, "the machines differ" + where);
    }
    std::cout << "EVOLUTION_TIME_EXACT timer=" << timer_count << " interrupts=" << law.interrupts
              << " first_at_rax=" << law.seen[0] << " tsc=" << law.clock << " steps=" << law.steps
              << " answered_by_law_steps=" << law.answered_steps << '\n';
  }
}

// Host-fed clock under the work clock, as in the app.
void host_fed_time() {
  for (const auto mode : {Mode::Law, Mode::WithoutLaw}) {
    const auto out = run(mode, 40000, true);
    const auto name = std::string(mode == Mode::Law ? "law" : "without law");
    require((mode == Mode::Law) == (out.answered_steps > kRounds), "the law took no part, or took part when off: " + name);
    // The RDTSC near the end synchronised the clock: everything up to it earned credit, once.
    require(out.work.steps <= out.steps && out.steps - out.work.steps < 64,
            "retired instructions and credited work differ (" + name + "): " + std::to_string(out.steps) + " against " +
                std::to_string(out.work.steps));
    require(out.work.granted_ns + out.work.idle_ns + out.work.stall_ns <= out.work.host_ns,
            "guest time ran ahead of host time: " + name);
    // 32 million instructions pay for one second: 31.25 ns each. Time that
    // passes with the processor halted (after its HLT) is counted apart.
    require(out.work.granted_ns * 32 <= out.work.steps * 1000,
            "guest time ran ahead of the work that pays for it: " + name);
    require(out.work.stall_releases == 0, "a processor that was retiring work was treated as stalled: " + name);
    require(out.clock != 0 && out.interrupts < 1000, "the clock did not move, or interrupts stormed: " + name);
    std::cout << "EVOLUTION_TIME_HOST_FED " << name << " steps=" << out.steps << " credited_steps=" << out.work.steps
              << " host_ns=" << out.work.host_ns << " granted_ns=" << out.work.granted_ns
              << " discarded_credit_ns=" << out.work.discarded_credit_ns << " interrupts=" << out.interrupts
              << " answered_by_law_steps=" << out.answered_steps << '\n';
  }
}
}  // namespace

int main() {
  try {
    exact_time();
    host_fed_time();
    std::cout << "EVOLUTION_TIME_BOARD_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "EVOLUTION_TIME_BOARD_FAIL " << error.what() << '\n';
    return 1;
  }
}
