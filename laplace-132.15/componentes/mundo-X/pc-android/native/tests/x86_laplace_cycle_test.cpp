#include <pc_machine.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

// Laplace in the processor: a closed cycle of translated work is proven by
// returning to the same RIP, general registers and arithmetic flags with no
// store in between. Every case runs the same guest program on two machines,
// one with Laplace off, and requires the same architectural result after the
// same number of retired instructions. Off must stay exactly the old dispatch.
namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using Mode = Cpu::LaplaceCycleMode;
constexpr std::uint64_t stack = 0x19000, data = 0x30000, idt = 0xd000, handler = 0xc000;
unsigned checks = 0;
void check(bool value, const std::string& context) {
  ++checks;
  if (!value) throw std::runtime_error(context);
}
void put(Cpu& c, std::uint64_t at, const std::vector<std::uint8_t>& bytes) {
  c.memory.write_block(at, bytes.data(), bytes.size());
}
void rel32(std::vector<std::uint8_t>& p, std::uint64_t at, std::uint64_t target) {
  const auto value = std::uint32_t(target - (at + p.size() + 4));
  for (unsigned i = 0; i < 4; ++i) p.push_back(std::uint8_t(value >> (8 * i)));
}
// body; JNZ target; HLT
std::vector<std::uint8_t> jnz(std::uint64_t at, std::uint64_t target, std::vector<std::uint8_t> body) {
  body.push_back(0x0f); body.push_back(0x85);
  rel32(body, at, target);
  body.push_back(0xf4);
  return body;
}
// body; JMP target
std::vector<std::uint8_t> jmp(std::uint64_t at, std::uint64_t target, std::vector<std::uint8_t> body) {
  body.push_back(0xe9);
  rel32(body, at, target);
  return body;
}

struct Program {
  const char* name;
  std::uint64_t entry;
  unsigned period;  // steps per turn of the loop, 0 when it is not a closed cycle
  std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> code;
};
// A waits on [RSI]; B copies and clears registers. Reads RAM, writes none.
Program spin_on_ram() {
  return {"spin-on-ram", 0x20000, 6, {
      {0x20000, jnz(0x20000, 0x21000, {0x8b, 0x06, 0x85, 0xc0})},  // MOV EAX,[RSI]; TEST EAX,EAX
      {0x21000, jmp(0x21000, 0x20000, {0x89, 0xc1, 0x31, 0xd2})}}};  // MOV ECX,EAX; XOR EDX,EDX
}
// Register-only blocks: the translator chains them natively.
Program spin_on_registers() {
  return {"spin-on-registers", 0x22000, 5, {
      {0x22000, jnz(0x22000, 0x23000, {0x89, 0xc1, 0x85, 0xc0})},  // MOV ECX,EAX; TEST EAX,EAX
      {0x23000, jmp(0x23000, 0x22000, {0x89, 0xca})}}};              // MOV EDX,ECX
}
// A counter: the same RIP comes back with different registers.
Program progressing_loop() {
  return {"progressing-loop", 0x24000, 0, {
      {0x24000, jnz(0x24000, 0x25000, {0xff, 0xc9})},                // DEC ECX
      {0x25000, jmp(0x25000, 0x24000, {0x8b, 0x06})}}};              // MOV EAX,[RSI]
}
// Identical registers every turn, but it stores: never a proof.
Program storing_loop() {
  return {"storing-loop", 0x26000, 0, {
      {0x26000, jnz(0x26000, 0x27000, {0x89, 0x46, 0x08, 0x85, 0xc0})},  // MOV [RSI+8],EAX; TEST
      {0x27000, jmp(0x27000, 0x26000, {0x89, 0xc1, 0x31, 0xd2})}}};
}
// PAUSE is interpreted: the chain of translated retirements breaks each turn.
Program paused_loop() {
  return {"paused-loop", 0x28000, 0, {
      {0x28000, jnz(0x28000, 0x29000, {0x8b, 0x06, 0x85, 0xc0})},
      {0x29000, jmp(0x29000, 0x28000, {0xf3, 0x90})}}};
}

void boot(PcMachine& m, const Program& program, Mode mode, std::uint32_t lock = 1) {
  m.boot_long_mode_demo();
  m.run(4000);
  check(m.cpu.is_long_mode() && m.cpu.halted && !m.cpu.fault, "boot fixture");
  m.cpu.enable_page_translation_cache();
  m.cpu.enable_ether_arm64_blocks(true);
  m.enable_boot_acceleration();
  m.cpu.set_laplace_cycle_mode(mode);
  for (const auto& [at, bytes] : program.code) put(m.cpu, at, bytes);
  m.cpu.write32(data, lock);
  m.cpu.write32(data + 8, 0);
  for (unsigned r = 0; r < 16; ++r) m.cpu.regs[r] = 0x1111111100000000ULL * (r + 1) + r;
  m.cpu.regs[Cpu::ESP] = stack;
  m.cpu.regs[Cpu::ESI] = data;
  m.cpu.regs[Cpu::EAX] = 0x55;
  m.cpu.regs[Cpu::ECX] = 1'000'000'000;
  m.cpu.eip = program.entry;
  m.cpu.eflags = 2 | Cpu::IF;
  m.cpu.halted = false;
}

struct State {
  std::array<std::uint64_t, 16> regs;
  std::uint64_t rip, instructions;
  std::uint32_t flags;
  bool halted;
  bool operator==(const State& other) const {
    return regs == other.regs && rip == other.rip && instructions == other.instructions &&
           flags == other.flags && halted == other.halted;
  }
};
State state(Cpu& c) {
  // Resolve deferred arithmetic flags through the architectural reader.
  for (auto bit : {Cpu::CF, Cpu::PF, Cpu::AF, Cpu::ZF, Cpu::SF, Cpu::OF}) (void)c.flag(bit);
  return {c.regs, c.eip, c.instructions, c.eflags | 2U, c.halted};
}
void same(Cpu& a, Cpu& b, const std::string& name) {
  const auto x = state(a), y = state(b);
  if (!(x == y)) {
    std::cerr << "case=" << name << std::hex << " rip " << x.rip << "/" << y.rip << " flags " << x.flags << "/"
              << y.flags << std::dec << " steps " << x.instructions << "/" << y.instructions << " halted "
              << x.halted << "/" << y.halted << "\n";
    for (unsigned i = 0; i < 16; ++i)
      if (x.regs[i] != y.regs[i]) std::cerr << "reg=" << i << std::hex << " " << x.regs[i] << "/" << y.regs[i] << std::dec << "\n";
    check(false, "architectural mismatch: " + name);
  }
  ++checks;
}
// The serialized BSP path: no bus, no turn to hand over. Grants are exactly
// `grant` steps unless the guest halts.
void run_grants(PcMachine& m, unsigned grants, unsigned grant) {
  const auto far = PcMachine::RunClock::now() + std::chrono::hours(1);
  for (unsigned i = 0; i < grants && !m.cpu.halted; ++i) m.run(grant, far);
}

// Off, Observe and Act retire the same instructions to the same state. Act
// answers the repeated turns of a proven cycle in closed form.
void exact_against_off(const Program& program) {
  PcMachine off, observe, act;
  boot(off, program, Mode::Off);
  boot(observe, program, Mode::Observe);
  boot(act, program, Mode::Act);
  for (unsigned grant : {7U, 64U, 1000U, 65'537U}) {
    for (auto* m : {&off, &observe, &act}) run_grants(*m, 3, grant);
    same(off.cpu, observe.cpu, std::string(program.name) + " observe grant " + std::to_string(grant));
    same(off.cpu, act.cpu, std::string(program.name) + " act grant " + std::to_string(grant));
  }
  const auto& o = off.cpu.laplace_cycle_stats();
  const auto& w = observe.cpu.laplace_cycle_stats();
  const auto& a = act.cpu.laplace_cycle_stats();
  check(o.snapshots == 0 && o.proofs == 0 && o.jumps == 0, std::string(program.name) + ": Off recorded work");
  check(w.jumps == 0 && w.yields == 0, std::string(program.name) + ": Observe acted");
  if (program.period) {
    check(w.proofs > 0 && a.proofs > 0, std::string(program.name) + ": closed cycle never proven");
    check(w.longest_cycle % program.period == 0, std::string(program.name) + ": proven cycle is not whole turns");
    check(a.jumps > 0 && a.jumped_steps > 0, std::string(program.name) + ": Act never answered in closed form");
    check(a.jumped_steps % program.period == 0, std::string(program.name) + ": jumped part of a turn");
  } else {
    check(w.proofs == 0 && a.proofs == 0 && a.jumps == 0, std::string(program.name) + ": false proof");
  }
  std::cout << "LAPLACE_EXACT_PASS program=" << program.name << " proofs=" << a.proofs
            << " jumps=" << a.jumps << " jumped_steps=" << a.jumped_steps
            << " observe_repeated_steps=" << w.repeated_steps << "\n";
}

// The lock is released between grants, at every phase of the turn. A head
// recorded before the release must not carry a jump past the exit.
void release_at_every_phase() {
  const auto program = spin_on_ram();
  for (unsigned phase = 0; phase < 2 * program.period; ++phase) {
    PcMachine off, act;
    boot(off, program, Mode::Off);
    boot(act, program, Mode::Act);
    for (auto* m : {&off, &act}) {
      run_grants(*m, 4, 999);
      run_grants(*m, 1, 1 + phase);
      m->cpu.write32(data, 0);
      run_grants(*m, 8, 1000);
    }
    same(off.cpu, act.cpu, "release phase " + std::to_string(phase));
    check(act.cpu.halted, "loop did not exit after the release");
  }
  std::cout << "LAPLACE_RELEASE_PASS phases=" << 2 * program.period << "\n";
}

// The device bounds every grant. The interrupt must arrive at the same
// instruction and RIP with Laplace answering cycles between ticks.
void interrupt_at_device_edge() {
  struct Result {
    State state;
    std::uint64_t irq_ip, irq_steps, ticks, jumped;
  };
  const auto execute = [](Mode mode, std::uint64_t edge) {
    PcMachine m;
    boot(m, spin_on_ram(), mode);
    auto& c = m.cpu;
    c.idtr = {0xfff, idt};
    c.write64(idt + 0x40 * 16, handler | (0x18ULL << 16) | (0x8eULL << 40));
    c.write64(idt + 0x40 * 16 + 8, 0);
    put(c, handler, {0x49, 0xff, 0xc5, 0x48, 0xcf});  // INC R13; IRETQ.
    std::uint64_t ticks = 0, irq_ip = 0, irq_steps = 0;
    const auto start = c.instructions;
    m.device_step_hook = [&] {
      if (++ticks != edge) return;
      irq_ip = c.eip;
      irq_steps = c.instructions - start;
      check(c.raise_external_irq(0x40), "IRQ delivery failed");
    };
    m.device_batch_limit_hook = [&](unsigned budget) {
      return ticks < edge ? std::min<std::uint64_t>(budget, edge - ticks) : budget;
    };
    m.device_batch_advance_hook = [&](unsigned extra) { ticks += extra; };
    const auto far = PcMachine::RunClock::now() + std::chrono::hours(1);
    m.run(3 * edge, far);
    check(!c.fault && !c.halted, "IRQ fixture faulted");
    return Result{state(c), irq_ip, irq_steps, ticks, c.laplace_cycle_stats().jumped_steps};
  };
  for (std::uint64_t edge : {17ULL, 1'001ULL, 100'003ULL}) {
    const auto off = execute(Mode::Off, edge), act = execute(Mode::Act, edge);
    check(off.state == act.state && off.irq_ip == act.irq_ip && off.irq_steps == act.irq_steps &&
          off.ticks == act.ticks, "a closed-form answer crossed the device edge " + std::to_string(edge));
    check(act.state.regs[13] == 0x1111111100000000ULL * 14 + 13 + 1, "handler did not run exactly once");
    if (edge > 1000) check(act.jumped > 0, "no closed-form answer between device edges");
    std::cout << "LAPLACE_IRQ_PASS edge=" << edge << " irq_step=" << act.irq_steps
              << " jumped_steps=" << act.jumped << "\n";
  }
}

// With the bus held, Act hands the turn over instead: run() returns early,
// exactly where an Off processor would be after the same steps.
void hand_over_with_bus() {
  const auto program = spin_on_ram();
  PcMachine act, off;
  boot(act, program, Mode::Act);
  boot(off, program, Mode::Off);
  // Compile both blocks first; a block still being admitted retires through
  // the interpreter and restarts the proof.
  run_grants(act, 2, 1000);
  run_grants(off, 2, 1000);
  same(act.cpu, off.cpu, "hand-over warm-up");
  const auto jumps = act.cpu.laplace_cycle_stats().jumps;
  std::mutex mutex;
  std::unique_lock<std::mutex> lock(mutex);
  const auto far = PcMachine::RunClock::now() + std::chrono::hours(1);
  std::uint64_t handed = 0;
  for (unsigned turn = 0; turn < 4; ++turn) {
    bool yielded = false;
    const auto before = act.cpu.instructions;
    act.run(10'000, far, false, &lock, &yielded);
    const auto retired = act.cpu.instructions - before;
    check(yielded, "a proven cycle under the bus did not hand the turn over");
    check(lock.owns_lock(), "hand-over lost the bus");
    check(retired > 0 && retired <= 3 * program.period, "hand-over came late: " + std::to_string(retired));
    run_grants(off, 1, unsigned(retired));
    same(act.cpu, off.cpu, "hand-over turn " + std::to_string(turn));
    ++handed;
  }
  const auto& stats = act.cpu.laplace_cycle_stats();
  check(stats.yields == handed && stats.jumps == jumps, "hand-over counted wrong");
  // Observe under the bus never hands over.
  PcMachine observe;
  boot(observe, program, Mode::Observe);
  bool yielded = false;
  const auto before = observe.cpu.instructions;
  observe.run(10'000, far, false, &lock, &yielded);
  check(!yielded && observe.cpu.instructions - before == 10'000, "Observe handed a turn over");
  check(observe.cpu.laplace_cycle_stats().proofs > 0, "Observe under the bus proved nothing");
  std::cout << "LAPLACE_HANDOVER_PASS turns=" << handed << "\n";
}

// Switching to Off mid-session stops all observation at once.
void switch_off_mid_session() {
  const auto program = spin_on_ram();
  PcMachine m;
  boot(m, program, Mode::Act);
  run_grants(m, 2, 1000);
  const auto proofs = m.cpu.laplace_cycle_stats().proofs;
  check(proofs > 0, "fixture never proved its cycle");
  m.cpu.set_laplace_cycle_mode(Mode::Off);
  const auto snapshots = m.cpu.laplace_cycle_stats().snapshots;
  run_grants(m, 2, 1000);
  check(m.cpu.laplace_cycle_stats().snapshots == snapshots && m.cpu.laplace_cycle_stats().proofs == proofs,
        "Off still observed");
  std::cout << "LAPLACE_SWITCH_PASS\n";
}

struct Timing {
  std::uint64_t ns, jumped, repeated;
};
Timing timed_run(const Program& program, Mode mode, std::uint64_t steps) {
  PcMachine m;
  boot(m, program, mode);
  // Warm the translation cache outside the timed window.
  run_grants(m, 1, 1000);
  const auto start = std::chrono::steady_clock::now();
  run_grants(m, unsigned(steps / 50'000), 50'000);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
  return {std::uint64_t(ns), m.cpu.laplace_cycle_stats().jumped_steps, m.cpu.laplace_cycle_stats().repeated_steps};
}
// Median of three per mode. The spin is what Act answers; the counter and
// the storing loop never prove anything and show what watching costs.
void benchmark(std::uint64_t steps) {
  const std::array<Program, 3> programs{spin_on_ram(), progressing_loop(), storing_loop()};
  std::cout << "LAPLACE_BENCH {\"guest_steps\":" << steps;
  for (const auto& program : programs) {
    for (auto mode : {Mode::Off, Mode::Observe, Mode::Act}) {
      std::array<std::uint64_t, 3> ns{};
      Timing last{};
      for (auto& sample : ns) {
        last = timed_run(program, mode, steps);
        sample = last.ns;
      }
      std::sort(ns.begin(), ns.end());
      const char* name = mode == Mode::Off ? "off" : mode == Mode::Observe ? "observe" : "act";
      std::cout << ",\"" << program.name << '_' << name << "_ns\":" << ns[1];
      if (mode == Mode::Act) std::cout << ",\"" << program.name << "_act_jumped_steps\":" << last.jumped;
    }
  }
  std::cout << "}\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (!Cpu::ether_arm64_host()) {
      std::cout << "LAPLACE_CYCLE_SKIP native ARM64 execution required\n";
      return 77;
    }
    std::uint64_t bench_steps = 2'000'000;
    if (argc > 2 && std::string(argv[1]) == "--bench-steps") bench_steps = std::strtoull(argv[2], nullptr, 10);
    for (const auto& program : {spin_on_ram(), spin_on_registers(), progressing_loop(), storing_loop(), paused_loop()})
      exact_against_off(program);
    release_at_every_phase();
    interrupt_at_device_edge();
    hand_over_with_bus();
    switch_off_mid_session();
    if (bench_steps) benchmark(bench_steps);
    std::cout << "LAPLACE_CYCLE_PASS {\"checks\":" << checks << "}\n";
  } catch (const std::exception& e) {
    std::cerr << "LAPLACE_CYCLE_FAIL " << e.what() << "\n";
    return 1;
  }
}
