// A real ring-3 loop. Both portable entry points must stop at the same
// observation boundary, including when another law could resolve the loop.
#include "pc_machine.hpp"
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Clock = std::chrono::steady_clock;
using Dispatch = cosmic_pc::LaplaceDispatch;
using U = std::uint64_t;
constexpr U ip = 0xa100, a = 0xa5182def19839801ULL, b = 0xc2180ac124356712ULL;
constexpr unsigned rounds = 65, instructions = 3, grant = rounds * instructions;
constexpr std::uint8_t program[] = {
    0x48,0x31,0xd8,   // XOR RAX,RBX
    0x48,0x83,0xe9,1, // SUB RCX,1
    0x75,0xf7};       // JNZ -9

void check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void step(Cpu& c, unsigned count) {
  for (unsigned i = 0; i < count; ++i)
    check(c.step() == StepResult::Executed && !c.fault, "scalar step");
}

void boot(PcMachine& m, bool enabled) {
  m.boot_long_mode_demo();
  auto& c = m.cpu;
  for (unsigned i = 0; i < 5000 && !c.is_long_mode(); ++i) step(c, 1);
  check(c.is_long_mode() && c.cpl() == 0 && c.cr3 == 0x1000, "long mode");
  // Same user mapping and IRETQ frame as windows_boot_readiness_test.
  c.write64(0x1000, 0x2007);
  c.write64(0x2000, 0x3007);
  c.write64(0x3000, 0x87);
  c.gdtr = {0x2f, 0x14000};
  c.write64(0x14018, 0x00af9b000000ffffULL);
  c.write64(0x14020, 0x00affb000000ffffULL);
  c.write64(0x14028, 0x00cff3000000ffffULL);
  constexpr std::uint8_t enter[] = {
      0x6a,0x2b,0x68,0,0,0x1a,0,0x6a,2,0x6a,0x23,0x68,0,0xa1,0,0,0x48,0xcf};
  c.memory.write_block(0xa000, enter, sizeof enter);
  c.memory.write_block(ip, program, sizeof program);
  c.eip = 0xa000;
  step(c, 6);
  check(c.cpl() == 3 && c.eip == ip, "IRETQ");
  m.enable_boot_acceleration();
  c.enable_page_translation_cache();
  c.enable_ether_arm64_blocks(false);
  c.set_law_composer(true);
  c.set_composer_first(true);
  c.enable_laplace_circuit(true);
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  c.set_memory_law_examine_pace(0);
  c.regs[Cpu::EAX] = a;
  c.regs[Cpu::EBX] = b;
  c.regs[Cpu::ECX] = rounds + 1;
  step(c, instructions);
  c.enable_quantum_x86(enabled);
  check(c.eip == ip && c.regs[Cpu::ECX] == rounds && c.state_vector_batch_candidate()
        && c.memory_law_candidate(false), "loop entry");
}

enum class Guard { None, Oracle, Expired, DirectExpired };
void run(bool memory, bool enabled, Guard guard) {
  auto m = std::make_unique<PcMachine>(4U << 20);
  boot(*m, enabled);
  auto& c = m->cpu;
  const auto regs = c.regs;
  const auto flags = c.eflags;
  const U start = c.instructions, cycles = c.clock_cycles();
  const auto before = c.quantum_x86_stats();
  unsigned entered = 0, left = 0;
  if (guard == Guard::Oracle) {
    c.oracle_before_step = [&](Cpu&) { ++entered; };
    c.oracle_after_step = [&](Cpu&) { ++left; };
  }
  const auto expired = Clock::now() - std::chrono::milliseconds(1);
#ifndef REVERSE_BENCH_Q1
  if(guard==Guard::DirectExpired)
    check(!(memory?c.try_memory_law_batch(grant,nullptr,expired):c.try_state_vector_batch(grant,expired)),
          "direct deadline ignored");
#endif
  const unsigned retired = guard==Guard::DirectExpired?0u:guard == Guard::Expired
      ? c.try_directed_batch(Dispatch::Boot, grant, false, false, memory, false,
                             !memory, nullptr, expired).steps
      : memory ? c.try_memory_law_batch(grant) : c.try_state_vector_batch(grant);
  const auto work = c.quantum_x86_stats();
  if (guard == Guard::None) {
    check(retired == grant, "control did not use this route");
    check(work.loop_steps - before.loop_steps == (enabled ? grant - instructions : 0),
          "incorrect projection accounting");
  } else {
    check(!retired && c.instructions == start && c.clock_cycles() == cycles &&
          c.regs == regs && c.eflags == flags && c.eip == ip && !c.halted && !c.fault,
          "guard allowed retirement");
    check(work.graphs == before.graphs && work.loop_steps == before.loop_steps &&
          work.alu_calls == before.alu_calls && !entered && !left, "work under a guard");
    step(c, grant);
    const unsigned observed = guard == Guard::Oracle ? grant : 0;
    check(entered == observed && left == observed, "missing oracle observations");
  }
  auto expected = regs;
  expected[Cpu::EAX] = a;
  expected[Cpu::ECX] = 0;
  check(c.instructions == start + grant && c.regs == expected && c.eip == ip + sizeof program
        && c.eflags == 0x46 && !c.fault && !c.halted, "loop result");
}
} // namespace

int main() {
  unsigned failed = 0;
  for (bool enabled : {false,true}) for (bool memory : {false,true})
    for (auto guard : {Guard::None, Guard::Oracle, Guard::Expired
#ifndef REVERSE_BENCH_Q1
                       ,Guard::DirectExpired
#endif
                     }) {
      try { run(memory, enabled, guard); }
      catch (const std::exception& e) {
        ++failed;
        std::cerr << "GUARDS_FAIL quantum=" << enabled << " route=" << (memory ? "memory" : "registers")
                  << " guard=" << (guard == Guard::None ? "none" : guard == Guard::Oracle ? "oracle" : "expired")
                  << " " << e.what() << '\n';
      }
    }
  if (failed) return 1;
  std::cout << "QUANTUM_X86_GUARDS_PASS cpl=3 controls=4 oracle=4 expired=4"
#ifndef REVERSE_BENCH_Q1
            << " direct_expired=4 cases=16"
#endif
            << " steps_observed=" << 4*grant << " differences=0\n";
}
