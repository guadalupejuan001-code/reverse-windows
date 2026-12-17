#include "c06_motherboard.hpp"
#include "pc_machine.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
constexpr std::uint64_t lapic = PcMotherboardC06::kLocalApic;
constexpr std::uint32_t masked = 1U << 16;
constexpr std::uint32_t periodic = 1U << 17;
constexpr std::uint32_t deadline_mode = 2U << 17;
constexpr std::uint32_t vector = 0x42;
unsigned checks = 0;

void require(bool ok, const char* reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

struct Fixture {
  PcMachine pc{16U << 20};
  std::unique_ptr<PcMotherboardC06> board;

  explicit Fixture(unsigned processors = 1) {
    pc.cpu.use_windows_x64_profile();
    pc.boot_long_mode_demo();
    bool ready = false;
    for (unsigned i = 0; i < 10000; ++i) {
      require(pc.cpu.step() != cosmic_pc::StepResult::Faulted, "fixture boot faulted");
      if (std::string(pc.cpu.mode_name()) == "protected32" && pc.cpu.segments[Cpu::SS] == 0x10) {
        ready = true;
        break;
      }
    }
    require(ready, "fixture did not reach protected CPL0");
    board = std::make_unique<PcMotherboardC06>(pc, nullptr, reverse_windows::AtapiCdrom::Reader{},
        0, std::filesystem::path{}, nullptr, cosmic_pc::CpuTopology{processors, 1});
    pc.cpu.set_flag(Cpu::IF, false);
    pc.cpu.write8(0xa000, 0x0f);
    pc.cpu.write8(0xa001, 0x30); // WRMSR
    pc.cpu.write8(0xa002, 0x0f);
    pc.cpu.write8(0xa003, 0x32); // RDMSR
  }

  void write(unsigned offset, std::uint32_t value) { pc.cpu.write32(lapic + offset, value); }
  std::uint32_t read(unsigned offset) { return pc.cpu.read32(lapic + offset); }
  void advance(unsigned ticks) { pc.device_batch_advance_hook(ticks); }

  void write_msr(unsigned msr, std::uint64_t value) {
    auto& cpu = pc.cpu;
    cpu.eip = 0xa000;
    cpu.halted = false;
    cpu.regs[Cpu::ECX] = msr;
    cpu.regs[Cpu::EAX] = static_cast<std::uint32_t>(value);
    cpu.regs[Cpu::EDX] = value >> 32;
    require(cpu.step() == cosmic_pc::StepResult::Executed, "WRMSR faulted");
  }

  std::uint64_t read_msr(unsigned msr) {
    auto& cpu = pc.cpu;
    cpu.eip = 0xa002;
    cpu.halted = false;
    cpu.regs[Cpu::ECX] = msr;
    require(cpu.step() == cosmic_pc::StepResult::Executed, "RDMSR faulted");
    return (std::uint64_t{cpu.regs[Cpu::EDX]} << 32) | std::uint32_t(cpu.regs[Cpu::EAX]);
  }
};

void software_disable_is_not_a_clock_stop() {
  Fixture f;
  require(f.read(0xf0) == 0xff, "reset must leave the software APIC disabled");
  f.write(0xf0, 0x1ff | (1U << 11));
  require(f.read(0xf0) == 0x1ff, "SVR bit 11 must not become global APIC enable");
  f.write(0x3e0, 0x0b); // Divide by one.
  f.write(0x320, periodic | vector);
  f.write(0x380, 7);
  f.advance(2);
  require(f.read(0x390) == 5, "countdown must run before software disable");

  f.write(0xf0, 0xff);
  require(f.read(0x320) == (masked | periodic | vector), "software disable must mask every LVT");
  f.write(0x320, periodic | vector);
  require(f.read(0x320) & masked, "software-disabled LAPIC must reject LVT unmasking");
  f.advance(17);
  require(f.read(0x390) == 2, "software-disabled periodic timer lost its phase");
  require(f.board->interrupt_state().pending == 0, "software-disabled expiry queued an IRQ");

  f.write(0xf0, 0x1ff);
  require(f.read(0x320) & masked, "software enable must not silently unmask the LVT");
  f.write(0x320, periodic | vector);
  f.advance(1);
  require(f.board->interrupt_state().pending == 0, "unmasking replayed an old timer expiry");
  f.advance(1);
  require(f.board->interrupt_state().pending == vector && f.read(0x390) == 7,
          "the next periodic expiry must latch exactly at its remaining count");
  f.write(0xf0, 0xff);
  require(f.board->interrupt_state().pending == vector, "software disable discarded an existing IRR bit");
  const auto counters = f.board->diagnostic_lapic_timer_snapshot(0).counters;
  require(counters.countdown_expirations == 3 && counters.countdown_signals == 1 &&
          counters.countdown_irr_latches == 1, "masked expirations must be distinct from queued IRQs");
  std::cout << "LAPIC_SOFTWARE_DISABLE_PASS countdown=continues mask=forced pending=preserved\n";
}

void divisor_and_large_count_boundaries() {
  constexpr std::array<unsigned, 8> encodings{{0, 1, 2, 3, 8, 9, 10, 11}};
  constexpr std::array<unsigned, 8> divisors{{2, 4, 8, 16, 32, 64, 128, 1}};
  Fixture f;
  f.write(0xf0, 0x1ff);
  f.write(0x320, masked | vector);
  for (unsigned i = 0; i < encodings.size(); ++i) {
    f.write(0x3e0, encodings[i]);
    f.write(0x380, UINT32_MAX);
    require(f.read(0x390) == UINT32_MAX, "large initial count overflowed");
    f.advance(divisors[i] - 1);
    require(f.read(0x390) == UINT32_MAX, "divider advanced the counter before a full period");
    f.advance(1);
    require(f.read(0x390) == UINT32_MAX - 1, "divider mapping or decrement is wrong");
    f.write(0x380, 3);
    f.advance(3 * divisors[i]);
    require(f.read(0x390) == 0, "masked one-shot timer must expire to zero");
    f.advance(19 * divisors[i]);
    require(f.read(0x390) == 0, "one-shot timer restarted without an initial-count write");
  }
  f.write(0x320, periodic | masked | vector);
  f.advance(500);
  require(f.read(0x390) == 0, "changing to periodic mode restarted a stopped timer");
  f.write(0x380, 0);
  f.advance(500);
  require(f.read(0x390) == 0, "zero initial count must stop periodic mode");
  require(f.board->interrupt_state().pending == 0, "masked/zero timer latched an IRQ");
  std::cout << "LAPIC_DIVISOR_BOUNDARIES_PASS divisors=8 initial=UINT32_MAX zero=stops\n";
}

void periodic_long_advance_keeps_phase() {
  Fixture f;
  f.write(0xf0, 0x1ff);
  f.write(0x3e0, 1); // Divide by four.
  f.write(0x320, periodic | vector);
  f.write(0x380, 7);
  // 100 complete periods and three prescaler ticks: reload is seven,
  // current count is ceil((28 - 3) / 4) = seven, with one IRR vector.
  f.advance(100 * 28 + 3);
  require(f.read(0x390) == 7 && f.board->interrupt_state().pending == vector,
          "a long periodic advance lost phase or failed to coalesce the IRQ");
  f.advance(1);
  require(f.read(0x390) == 6, "fractional divider phase was rounded away");
  f.advance(24);
  require(f.read(0x390) == 7 && f.board->interrupt_state().pending == vector,
          "a full period after a long advance did not reload exactly");
  const auto counters = f.board->diagnostic_lapic_timer_snapshot(0).counters;
  require(counters.countdown_expirations == 101 && counters.countdown_signals == 101 &&
          counters.countdown_irr_latches == 1, "expiry counters must distinguish periodic IRR coalescing");
  f.write(0x380, 0);
  f.advance(100);
  require(f.read(0x390) == 0 && f.board->interrupt_state().pending == vector,
          "stopping the timer must preserve the already-pending IRQ");
  std::cout << "LAPIC_PERIODIC_PHASE_PASS elapsed_periods=101 irr=coalesced\n";
}

void tsc_writes_and_deadline_contract() {
  Fixture f;
  auto& cpu = f.pc.cpu;
  f.board->enable_tsc_deadline();
  f.write(0xf0, 0x1ff);
  f.write(0x3e0, 0x0b);
  f.write(0x320, masked | vector);
  f.write(0x380, 100);
  f.write_msr(0x10, 1'000'000);
  f.write_msr(0x10, 0);
  require(f.read(0x390) == 100, "IA32_TSC writes changed the countdown timer");
  f.advance(7);
  require(f.read(0x390) == 93, "countdown timer stopped following board ticks");
  f.write_msr(0x6e0, cpu.sampled_tsc() + 4096);
  require(f.read_msr(0x6e0) == 0, "deadline MSR must ignore writes outside deadline mode");

  f.write(0x320, deadline_mode | vector);
  f.write(0x380, UINT32_MAX);
  require(f.read(0x390) == 0, "deadline mode must always read zero current count");
  f.write_msr(0x10, 10'000);
  f.write_msr(0x6e0, 20'000);
  f.write_msr(0x10, 1'000);
  require(f.read_msr(0x6e0) == 20'000 && f.board->interrupt_state().pending == 0,
          "writing TSC backward must preserve a future deadline");
  f.write_msr(0x10, 20'000);
  require(f.read_msr(0x6e0) == 0 && f.board->interrupt_state().pending == vector,
          "writing TSC forward to the deadline must immediately clear and signal it");
  const auto expired = f.board->diagnostic_lapic_timer_snapshot(0).counters.deadline_expirations;
  f.advance(1000);
  require(f.board->diagnostic_lapic_timer_snapshot(0).counters.deadline_expirations == expired,
          "a single deadline write expired more than once");

  f.write_msr(0x6e0, cpu.sampled_tsc() + 4096);
  f.write_msr(0x6e0, 0);
  require(f.read_msr(0x6e0) == 0, "zero deadline must disarm");
  f.write_msr(0x6e0, cpu.sampled_tsc() + 4096);
  f.write(0x320, vector);
  f.write(0x320, deadline_mode | vector);
  require(f.read_msr(0x6e0) == 0, "leaving deadline mode must discard an armed deadline");
  std::cout << "LAPIC_DEADLINE_CONTRACT_PASS reset=offset independent_countdown=1 backwards=1 once=1\n";
}

void snapshots_are_per_processor_and_read_only() {
  Fixture f(2);
  auto& cpu = f.pc.cpu;
  // The AP enters a flat protected data segment before accessing the LAPIC;
  // a 32-bit address in real mode still has a 64-KiB segment limit.
  cpu.write16(0x2800, 23);
  cpu.write32(0x2802, 0x2810);
  cpu.write64(0x2818, 0x00cf9a000000ffffULL);
  cpu.write64(0x2820, 0x00cf92000000ffffULL);
  constexpr std::uint8_t startup[] = {
    0xfa, 0x0f,0x01,0x16,0x00,0x28,
    0x0f,0x20,0xc0, 0x0c,0x01, 0x0f,0x22,0xc0,
    0x66,0xea,0x20,0x90,0x00,0x00,0x08,0x00
  };
  cpu.memory.write_block(0x9000, startup, sizeof(startup));
  // The BSP timer remains stopped, reproducing a valid mixed snapshot.
  std::vector<std::uint8_t> program{0x66,0xb8,0x10,0x00,0x8e,0xd8,0x8e,0xd0};
  const auto write32 = [&](unsigned offset, std::uint32_t value) {
    program.insert(program.end(), {0xc7, 0x05});
    for (unsigned byte = 0; byte < 4; ++byte)
      program.push_back(static_cast<std::uint8_t>((lapic + offset) >> (8 * byte)));
    for (unsigned byte = 0; byte < 4; ++byte)
      program.push_back(static_cast<std::uint8_t>(value >> (8 * byte)));
  };
  write32(0xf0, 0x1ff);
  write32(0x3e0, 0x0b);
  write32(0x320, masked | periodic | 0x43);
  write32(0x380, 100000);
  program.insert(program.end(), {0xfa, 0xf4});
  cpu.memory.write_block(0x9020, program.data(), program.size());
  cpu.write8(0xa100, 0xfa);
  cpu.write8(0xa101, 0xf4);
  cpu.eip = 0xa100;
  cpu.halted = false;
  f.write(0x310, 1U << 24);
  f.write(0x300, 0x609);
  f.board->run(128);
  if (const auto* failed = f.board->faulted_cpu())
    throw std::runtime_error(failed->fault ? failed->fault->describe() : "application processor faulted");
  const auto bsp = f.board->diagnostic_lapic_timer_snapshot(0);
  const auto ap = f.board->diagnostic_lapic_timer_snapshot(1);
  require(bsp.valid && ap.valid && ap.started && bsp.current_count == 0 && ap.current_count > 0,
          "per-CPU snapshots confused BSP timer state with the application processor");
  require(!bsp.software_enabled && ap.software_enabled && ap.masked && ap.initial_count == 100000,
          "snapshot did not preserve raw per-CPU timer programming");
  require(ap.counters.initial_count_writes == 1 && bsp.counters.initial_count_writes == 0 &&
          ap.counters.lvt_timer_writes == 1 && ap.counters.svr_writes == 1,
          "per-CPU programming counters are not isolated");
  require((bsp.apic_base & 0x100U) && !(ap.apic_base & 0x100U),
          "snapshot returned the BSP APIC_BASE for an application processor");
  require(ap.timer_sample_age_ticks == ap.board_tick - ap.timer_sample_tick &&
          ap.countdown_clock_hz == PcMachine::kVirtualCyclesPerSecond,
          "snapshot must report the age and units of the sampled countdown");

  unsigned clock_reads = 0;
  auto now = PcMotherboardC06::Clock::time_point{};
  f.board->enable_active_clock([&] {
    ++clock_reads;
    return now += std::chrono::microseconds(1);
  });
  const auto before = f.board->diagnostic_lapic_timer_snapshot(1);
  const auto reads_before = clock_reads;
  for (unsigned i = 0; i < 100; ++i) {
    const auto after = f.board->diagnostic_lapic_timer_snapshot(1);
    require(after.board_tick == before.board_tick && after.sampled_tsc == before.sampled_tsc &&
            after.current_count == before.current_count && after.pending == before.pending &&
            after.counters.countdown_expirations == before.counters.countdown_expirations,
            "diagnostic snapshot changed the clock, countdown, or IRR");
  }
  require(clock_reads == reads_before, "diagnostic snapshot sampled the host clock");
  require(!f.board->diagnostic_lapic_timer_snapshot(2).valid, "invalid CPU id produced a valid snapshot");
  std::cout << "LAPIC_SNAPSHOT_PASS cpus=2 bsp_stopped=1 ap_counting=1 reads=100 side_effects=0\n";
}

void interrupt_snapshot_preserves_priority_and_interrupted_ip() {
  Fixture f;
  auto& cpu = f.pc.cpu;
  cpu.idtr = {0x7ff, 0x4000};
  constexpr unsigned irq = 0xd1, handler = 0x5000, foreground = 0x6000;
  cpu.write64(cpu.idtr.base + 8 * irq,
              std::uint64_t(handler & 0xffff) | (8ULL << 16) | (0x8eULL << 40) |
              (std::uint64_t(handler >> 16) << 48));
  cpu.write8(handler, 0xcf); // IRETD
  cpu.write8(foreground - 1, 0x90);
  cpu.write8(foreground, 0x90);
  cpu.regs[Cpu::ESP] = 0x18000;
  cpu.eip = foreground - 1;
  cpu.halted = false;
  // Fixture stopped immediately after MOV SS. Retire its architectural
  // one-instruction interrupt shadow before asserting the APIC priority gate.
  require(cpu.step() == cosmic_pc::StepResult::Executed && cpu.eip == foreground,
          "fixture did not retire the MOV SS interrupt shadow");
  cpu.set_flag(Cpu::IF, true);
  f.write(0xf0, 0x1ff);
  f.write(0x80, 0x20);
  f.write(0x300, (1U << 18) | 47); // Self IPI, same priority class as TPR.
  f.board->advance_one();
  const auto blocked = f.board->diagnostic_lapic_timer_snapshot(0);
  require(blocked.pending == 47 && blocked.in_service == 0 && blocked.task_priority == 0x20 &&
          blocked.priority == 0x20 && blocked.last_irq_vector == 0 && cpu.eip == foreground,
          "priority-blocked IRQ47 was delivered or reported as an accepted interrupt");
  f.write(0x300, (1U << 18) | irq);
  f.board->advance_one();
  const auto accepted = f.board->diagnostic_lapic_timer_snapshot(0);
  require(!cpu.fault && cpu.eip == handler && accepted.pending == 47 && accepted.in_service == irq &&
          accepted.priority == 0xd0 && accepted.task_priority == 0x20 &&
          accepted.last_irq_vector == irq && accepted.last_irq_interrupted_rip == foreground &&
          accepted.in_service_interrupted_rip == foreground,
          "accepted IRQ snapshot lost its original instruction or confused TPR with PPR");
  f.write(0xb0, 0);
  require(cpu.step() == cosmic_pc::StepResult::Executed && cpu.eip == foreground,
          "snapshot instrumentation changed the interrupted guest return");
  const auto returned = f.board->diagnostic_lapic_timer_snapshot(0);
  require(returned.in_service == 0 && returned.in_service_interrupted_rip == 0 &&
          returned.last_irq_interrupted_rip == foreground && returned.pending == 47,
          "EOI lost the previous interrupted IP or unmasked the lower-priority IRQ");
  std::cout << "LAPIC_INTERRUPTED_IP_PASS irq47=blocked irq209=delivered return=unchanged\n";
}

void init_sipi_preserves_timestamp_but_resets_timer() {
  Fixture f(2);
  auto& cpu = f.pc.cpu;
  f.board->enable_tsc_deadline();
  // Give the BSP an independent offset; restarting AP1 must never change it.
  f.write_msr(0x10, 0x00123456);
  cpu.write16(0x2800, 23);
  cpu.write32(0x2802, 0x2810);
  cpu.write64(0x2818, 0x00cf9a000000ffffULL);
  cpu.write64(0x2820, 0x00cf92000000ffffULL);
  constexpr std::uint8_t startup[] = {
    0xfa, 0x0f,0x01,0x16,0x00,0x28,
    0x0f,0x20,0xc0, 0x0c,0x01, 0x0f,0x22,0xc0,
    0x66,0xea,0x20,0x90,0x00,0x00,0x08,0x00
  };
  cpu.memory.write_block(0x9000, startup, sizeof(startup));
  std::vector<std::uint8_t> program{0x66,0xb8,0x10,0x00,0x8e,0xd8,0x8e,0xd0};
  const auto immediate = [&](std::uint32_t value) {
    for (unsigned byte = 0; byte < 4; ++byte)
      program.push_back(static_cast<std::uint8_t>(value >> (8 * byte)));
  };
  const auto write_msr = [&](unsigned msr, std::uint64_t value) {
    program.push_back(0xb9); immediate(msr);
    program.push_back(0xb8); immediate(static_cast<std::uint32_t>(value));
    program.push_back(0xba); immediate(static_cast<std::uint32_t>(value >> 32));
    program.insert(program.end(), {0x0f, 0x30});
  };
  const auto read_msr = [&](unsigned msr, unsigned output) {
    program.push_back(0xb9); immediate(msr);
    program.insert(program.end(), {0x0f, 0x32, 0xa3}); immediate(output);
    program.insert(program.end(), {0x89, 0x15}); immediate(output + 4);
  };
  const auto write32 = [&](unsigned offset, std::uint32_t value) {
    program.insert(program.end(), {0xc7, 0x05});
    immediate(static_cast<std::uint32_t>(lapic + offset)); immediate(value);
  };
  constexpr std::uint32_t aux = 0x00fedcba;
  write_msr(0x10, 0x0000000212345678ULL);
  write_msr(0xc0000103, aux);
  write32(0xf0, 0x1ff);
  write32(0x320, deadline_mode | vector);
  write_msr(0x6e0, 0x0000000400000000ULL);
  read_msr(0xc0000103, 0x3500);
  program.insert(program.end(), {0xfa, 0xf4});
  cpu.memory.write_block(0x9020, program.data(), program.size());
  cpu.write8(0xa100, 0xfa);
  cpu.write8(0xa101, 0xf4);
  cpu.eip = 0xa100;
  cpu.halted = false;
  f.write(0x310, 1U << 24);
  f.write(0x300, 0x609);
  f.board->run(256);
  if (const auto* failed = f.board->faulted_cpu())
    throw std::runtime_error(failed->fault ? failed->fault->describe() : "AP first startup faulted");
  const auto before = f.board->diagnostic_lapic_timer_snapshot(1);
  const auto bsp_before = f.board->diagnostic_lapic_timer_snapshot(0);
  require(cpu.read32(0x3500) == aux && before.tsc_offset_ticks != 0 && before.tsc_deadline != 0,
          "AP fixture did not program its TSC, AUX, and deadline");

  f.write(0x300, 0xc500); // Directed INIT assert to AP1.
  f.board->run(64);
  const auto after_init = f.board->diagnostic_lapic_timer_snapshot(1);
  require(after_init.tsc_offset_ticks == before.tsc_offset_ticks,
          "INIT reset AP1's programmed IA32_TSC offset");
  require(!after_init.started && !after_init.software_enabled && after_init.masked &&
          after_init.mode == 0 && after_init.current_count == 0 && after_init.tsc_deadline == 0,
          "INIT must reset APIC/deadline state independently of the preserved TSC");
  require(after_init.counters.lvt_timer_writes == 0 && after_init.counters.deadline_writes == 0,
          "APIC-lifetime audit counters must reset on INIT");

  program = {0x66,0xb8,0x10,0x00,0x8e,0xd8,0x8e,0xd0};
  read_msr(0xc0000103, 0x3510);
  read_msr(0x10, 0x3518);
  read_msr(0x6e0, 0x3520);
  program.insert(program.end(), {0xfa, 0xf4});
  cpu.memory.write_block(0x9020, program.data(), program.size());
  f.write(0x300, 0x609);
  f.board->run(256);
  if (const auto* failed = f.board->faulted_cpu())
    throw std::runtime_error(failed->fault ? failed->fault->describe() : "AP second startup faulted");
  const auto after = f.board->diagnostic_lapic_timer_snapshot(1);
  const auto bsp_after = f.board->diagnostic_lapic_timer_snapshot(0);
  require(after.started && after.tsc_offset_ticks == before.tsc_offset_ticks && cpu.read32(0x3510) == aux,
          "SIPI reset the AP's preserved TSC offset or IA32_TSC_AUX");
  require(cpu.read64(0x3518) >= before.sampled_tsc && cpu.read64(0x3520) == 0 &&
          after.mode == 0 && after.masked && !after.software_enabled,
          "restart must preserve timestamp progress without restoring an armed timer");
  require(bsp_after.tsc_offset_ticks == bsp_before.tsc_offset_ticks &&
          bsp_after.shared_tsc_ticks >= bsp_before.shared_tsc_ticks,
          "restarting an AP changed the BSP offset or reset the shared clock");
  std::cout << "LAPIC_INIT_SIPI_TIMESTAMP_PASS tsc=preserved aux=preserved deadline=reset bsp=unchanged\n";
}
} // namespace

int main() {
  try {
    software_disable_is_not_a_clock_stop();
    divisor_and_large_count_boundaries();
    periodic_long_advance_keeps_phase();
    tsc_writes_and_deadline_contract();
    snapshots_are_per_processor_and_read_only();
    interrupt_snapshot_preserves_priority_and_interrupted_ip();
    init_sipi_preserves_timestamp_but_resets_timer();
    std::cout << "LAPIC_TIMER_CONTRACT_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "LAPIC_TIMER_CONTRACT_FAIL: " << e.what() << '\n';
    return 1;
  }
}
