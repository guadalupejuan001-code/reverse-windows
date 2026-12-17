#include "c06_motherboard.hpp"

#include <array>
#include <memory>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Laplace on the C06 board: two vCPU in long mode, each waiting on its own
// word of RAM with a loop that has no PAUSE and no store. The guest BSP starts
// the AP with real INIT/SIPI commands; the AP climbs to long mode by itself.
// In serialized SMP the board gives each processor its turn alone, so Act
// answers the cycles in closed form and must leave both processors exactly
// where Off leaves them. With worker threads the turn is handed over instead.
namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using Mode = Cpu::LaplaceCycleMode;
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr std::uint64_t kSpin = 0x20000, kSpinTail = 0x21000, kBspFlag = 0x30000, kApFlag = 0x30040;
constexpr std::uint64_t kGdtPointer = 0x8100, kBspEntry = 0x7200;
unsigned checks = 0;
void require(bool condition, const std::string& problem) {
  ++checks;
  if (!condition) throw std::runtime_error(problem);
}
void imm(std::vector<std::uint8_t>& p, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) p.push_back(std::uint8_t(value >> (8 * i)));
}
void rel32(std::vector<std::uint8_t>& p, std::uint64_t at, std::uint64_t target) {
  imm(p, std::uint32_t(target - (at + p.size() + 4)), 4);
}

void install(PcMachine& pc) {
  auto& cpu = pc.cpu;
  // LAPIC MMIO for the BSP's ICR writes, as in the SMP guest test.
  cpu.write64(0x2000 + 3 * 8, 0x6003);
  cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
  // The wait: MOV EAX,[RSI]; TEST EAX,EAX; JNZ tail; HLT. tail: MOV ECX,EAX; XOR EDX,EDX; JMP wait.
  std::vector<std::uint8_t> head{0x8b, 0x06, 0x85, 0xc0, 0x0f, 0x85};
  rel32(head, kSpin, kSpinTail);
  head.push_back(0xf4);
  std::vector<std::uint8_t> tail{0x89, 0xc1, 0x31, 0xd2, 0xe9};
  rel32(tail, kSpinTail, kSpin);
  cpu.memory.write_block(kSpin, head.data(), head.size());
  cpu.memory.write_block(kSpinTail, tail.data(), tail.size());
  cpu.write32(kBspFlag, 1);
  cpu.write32(kApFlag, 1);

  // BSP: INIT, deassert and SIPI to all but self, then wait on its own word.
  std::vector<std::uint8_t> bsp{0xbb, 0x00, 0x00, 0xe0, 0xfe,               // MOV EBX,FEE00000h
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0xc5, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0x85, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, kStartupVector, 0x06, 0x0c, 0x00,
                                0xbe};                                      // MOV ESI,flag
  imm(bsp, kBspFlag, 4);
  bsp.push_back(0xe9);
  rel32(bsp, kBspEntry, kSpin);
  cpu.memory.write_block(kBspEntry, bsp.data(), bsp.size());

  // AP: real mode to protected mode to long mode on the BSP's GDT and page
  // tables, then wait on its own word.
  constexpr std::uint64_t base = std::uint64_t(kStartupVector) << 12;
  std::vector<std::uint8_t> ap{0xfa, 0x31, 0xc0, 0x8e, 0xd8,                 // CLI; DS=0
                               0x66, 0x0f, 0x01, 0x16};                      // LGDT [ptr]
  imm(ap, kGdtPointer, 2);
  ap.insert(ap.end(), {0x0f, 0x20, 0xc0, 0x0c, 0x01, 0x0f, 0x22, 0xc0,      // CR0.PE
                       0x66, 0xea});
  const auto protected_pointer = ap.size();
  imm(ap, 0, 4);
  imm(ap, 0x08, 2);
  const auto protected_entry = ap.size();
  ap.insert(ap.end(), {0x66, 0xb8, 0x10, 0x00, 0x8e, 0xd8, 0x8e, 0xc0, 0x8e, 0xd0,
                       0xb8, 0x20, 0, 0, 0, 0x0f, 0x22, 0xe0,                  // CR4.PAE
                       0xb8, 0x00, 0x10, 0, 0, 0x0f, 0x22, 0xd8,              // CR3=1000h
                       0xb9, 0x80, 0, 0, 0xc0, 0x0f, 0x32,                    // RDMSR EFER
                       0x0d, 0x00, 0x01, 0, 0, 0x0f, 0x30,                    // LME; WRMSR
                       0x0f, 0x20, 0xc0, 0x0d, 0x00, 0x00, 0x01, 0x80, 0x0f, 0x22, 0xc0,  // PG
                       0xea});
  const auto long_pointer = ap.size();
  imm(ap, 0, 4);
  imm(ap, 0x18, 2);
  const auto long_entry = ap.size();
  ap.push_back(0xbe);
  imm(ap, kApFlag, 4);
  ap.push_back(0xe9);
  {
    std::vector<std::uint8_t> jump;
    imm(jump, std::uint32_t(kSpin - (base + ap.size() + 4)), 4);
    ap.insert(ap.end(), jump.begin(), jump.end());
  }
  for (unsigned i = 0; i < 4; ++i) {
    ap[protected_pointer + i] = std::uint8_t((base + protected_entry) >> (8 * i));
    ap[long_pointer + i] = std::uint8_t((base + long_entry) >> (8 * i));
  }
  cpu.memory.write_block(base, ap.data(), ap.size());
  std::vector<std::uint8_t> pointer;
  imm(pointer, cpu.gdtr.limit, 2);
  imm(pointer, cpu.gdtr.base, 4);
  cpu.memory.write_block(kGdtPointer, pointer.data(), pointer.size());

  cpu.eip = kBspEntry;
  cpu.halted = false;
  cpu.eflags = 2;
  cpu.a20_enabled = true;
}

struct Snapshot {
  std::array<std::uint64_t, 2> steps, rip;
  std::array<std::string, 2> state;
  std::array<std::uint64_t, 16> bsp_regs;
  bool operator==(const Snapshot& other) const {
    return steps == other.steps && rip == other.rip && state == other.state && bsp_regs == other.bsp_regs;
  }
};
Snapshot snapshot(const PcMotherboardC06& board, const PcMachine& pc) {
  Snapshot s;
  for (unsigned id = 0; id < 2; ++id) {
    s.steps[id] = board.processor_steps(id);
    s.rip[id] = board.processor_rip(id);
    s.state[id] = board.processor_state(id);
  }
  s.bsp_regs = pc.cpu.regs;
  return s;
}
std::string describe(const Snapshot& s) {
  std::string text;
  for (unsigned id = 0; id < 2; ++id)
    text += " cpu" + std::to_string(id) + "=" + s.state[id] + "@" + std::to_string(s.rip[id]) + "/" +
            std::to_string(s.steps[id]);
  return text;
}

struct Session {
  PcMachine pc{4U << 20, 64U << 20};
  std::unique_ptr<PcMotherboardC06> board;
  Session(Mode mode, bool threaded) {
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(pc.cpu.is_long_mode() && pc.cpu.halted && !pc.cpu.fault, "long64 fixture");
    // As the Android session does for the boot processor; the board does it for APs.
    pc.enable_boot_acceleration();
    pc.cpu.enable_page_translation_cache();
    pc.cpu.enable_ether_arm64_blocks();
    install(pc);
    board.reset(new PcMotherboardC06(pc, nullptr, {}, 0, {}, nullptr, {1, 2}));
    if (threaded) board->enable_threaded_smp(2);
    board->set_laplace_cycle_mode(mode);
  }
  void run(unsigned rounds, unsigned budget = 4096) {
    for (unsigned i = 0; i < rounds; ++i) {
      board->run(budget);
      if (const auto* fault = board->faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    }
  }
};

// Serialized turns: Off, Observe and Act agree on every processor's retired
// steps, RIP and state after the same board grants, through both releases.
void serialized_turns_match_off() {
  Session off(Mode::Off, false), observe(Mode::Observe, false), act(Mode::Act, false);
  const auto compare = [&](const std::string& when) {
    const auto o = snapshot(*off.board, off.pc), w = snapshot(*observe.board, observe.pc),
               a = snapshot(*act.board, act.pc);
    require(o == w, "Observe changed the board " + when + ":" + describe(o) + " vs" + describe(w));
    require(o == a, "Act changed the board " + when + ":" + describe(o) + " vs" + describe(a));
  };
  for (auto* s : {&off, &observe, &act}) s->run(64);
  compare("while both wait");
  require(off.board->processors_started() == 2 && std::string(off.board->processor_state(1)) == "running",
          "the AP did not start and wait");
  for (auto* s : {&off, &observe, &act}) {
    s->pc.cpu.write32(kApFlag, 0);
    s->run(8);
  }
  compare("after the AP release");
  require(std::string(act.board->processor_state(1)) == "halted", "the AP did not leave its wait");
  for (auto* s : {&off, &observe, &act}) {
    s->pc.cpu.write32(kBspFlag, 0);
    s->run(8);
  }
  compare("after the BSP release");
  require(act.pc.cpu.halted, "the BSP did not leave its wait");
  const auto o = off.board->laplace_cycle_totals().cycles, w = observe.board->laplace_cycle_totals().cycles,
             a = act.board->laplace_cycle_totals().cycles;
  require(o.snapshots == 0 && o.proofs == 0, "Off recorded cycles");
  require(w.proofs > 0 && w.jumps == 0 && w.yields == 0, "Observe acted or proved nothing");
  require(a.jumps > 0 && a.jumped_steps > 0 && a.yields == 0, "serialized Act did not answer in closed form");
  require(observe.board->laplace_cycle_totals().processors_with_proofs == 2, "both processors wait in a cycle");
  std::cout << "LAPLACE_BOARD_SERIAL_PASS steps=" << snapshot(*act.board, act.pc).steps[0] << "+"
            << snapshot(*act.board, act.pc).steps[1] << " jumped_steps=" << a.jumped_steps
            << " observe_repeated_steps=" << w.repeated_steps << "\n";
}

// Worker threads: the order of turns is up to the host, so only the outcome
// is compared. Act must hand turns over and both waits must still end.
void threaded_turns_hand_over() {
  Session act(Mode::Act, true);
  act.run(64);
  require(act.board->processors_started() == 2, "the AP did not start");
  const auto waiting = act.board->laplace_cycle_totals().cycles;
  require(waiting.yields + waiting.jumps > 0, "no Laplace action while both waited");
  act.pc.cpu.write32(kApFlag, 0);
  act.pc.cpu.write32(kBspFlag, 0);
  act.run(16);
  require(act.pc.cpu.halted && std::string(act.board->processor_state(1)) == "halted",
          "a wait did not end after its release:" + describe(snapshot(*act.board, act.pc)));
  const auto totals = act.board->laplace_cycle_totals().cycles;
  std::cout << "LAPLACE_BOARD_THREADED_PASS yields=" << totals.yields << " jumps=" << totals.jumps
            << " pause_yields=" << act.board->pause_yields() << "\n";
}
}  // namespace

int main() {
  try {
    if (!Cpu::ether_arm64_host()) {
      std::cout << "LAPLACE_BOARD_SKIP native ARM64 execution required\n";
      return 77;
    }
    serialized_turns_match_off();
    threaded_turns_hand_over();
    std::cout << "LAPLACE_BOARD_PASS {\"checks\":" << checks << "}\n";
  } catch (const std::exception& e) {
    std::cerr << "LAPLACE_BOARD_FAIL " << e.what() << "\n";
    return 1;
  }
}
