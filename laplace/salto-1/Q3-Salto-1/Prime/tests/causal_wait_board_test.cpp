#include "c06_motherboard.hpp"

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Third chain of the inversion: a processor waiting on a cause.
//
// Two vCPU in long mode on the real C06 board with worker threads. The AP
// waits for a lock word with the loops Windows uses (PAUSE, load, test,
// branch; and the variant with a spin counter and a mask). The BSP is the
// producer: it works for a while and then releases the lock. With the causal
// wait on, the AP is parked after Ether's description of its code shows a
// pure wait, its dependency goes to Bridge X, and it resumes when the lock
// changes. Everything the guest can observe at the end must be what the
// canonical machine produces; the turns and instructions the AP did not need
// are counted.
namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr std::uint64_t kApCode = 0x20000, kLock = 0x30000, kDone = 0x30040, kMask = 0x30080, kScratch = 0x300c0, kPointer = 0x30100;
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

enum class Loop { Plain, Counter, Storing, Indirect, IndirectRedirect, Moving };

void install(PcMachine& pc, Loop loop, std::uint32_t work) {
  auto& cpu = pc.cpu;
  cpu.write64(0x2000 + 3 * 8, 0x6003);
  cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
  cpu.write32(kLock, 1);
  cpu.write32(kDone, 0);
  cpu.write32(kMask, 0xffffffffU);
  cpu.write32(kScratch, 0);
  cpu.write64(kPointer, kLock);
  if (loop == Loop::Moving)
    for (unsigned i = 1; i < 16; ++i) cpu.write32(kLock + 4 * i, 1);

  // AP, entered with RSI = lock. It ends by storing a marker and halting.
  std::vector<std::uint8_t> code{0xbf};                     // MOV EDI,done
  imm(code, kDone, 4);
  code.insert(code.end(), {0x31, 0xdb});                   // XOR EBX,EBX
  const auto head = kApCode + code.size();
  if (loop == Loop::Counter) {
    code.insert(code.end(), {0xff, 0xc3, 0x85, 0x1d});     // head: INC EBX; TEST [rip+mask],EBX
    rel32(code, kApCode, kMask);
    code.insert(code.end(), {0x74, 0x00});                 // JE notify (patched below)
  }
  const auto notify_patch = code.size() - 1;
  const auto pause = kApCode + code.size();
  code.insert(code.end(), {0xf3, 0x90});                   // PAUSE
  if (loop == Loop::Storing) code.insert(code.end(), {0x89, 0x9e, 0xc0, 0, 0, 0});    // MOV [RSI+0C0h],EBX
  if (loop == Loop::Indirect || loop == Loop::IndirectRedirect) {
    code.insert(code.end(), {0x48, 0x8b, 0x35});           // MOV RSI,[RIP+pointer]
    rel32(code, kApCode, kPointer);
  }
  if (loop == Loop::Moving) {
    code.insert(code.end(), {0x48, 0x83, 0xc6, 0x04});     // ADD RSI,4
  }
  code.insert(code.end(), {0x8b, 0x06, 0x85, 0xc0, 0x75}); // MOV EAX,[RSI]; TEST EAX,EAX; JNZ back
  const auto back = loop == Loop::Counter ? head : pause;
  code.push_back(std::uint8_t(back - (kApCode + code.size() + 1)));
  code.insert(code.end(), {0xc7, 0x07, 0x34, 0x12, 0, 0, 0xf4});  // MOV DWORD [RDI],1234h; HLT
  if (loop == Loop::Counter) {
    code[notify_patch] = std::uint8_t(code.size() - (notify_patch + 1));
    code.push_back(0xf4);                                  // notify: HLT (never reached with this mask)
  }
  cpu.memory.write_block(kApCode, code.data(), code.size());

  // BSP: INIT, deassert and SIPI to all but self; then work; then release.
  std::vector<std::uint8_t> bsp{0xbb, 0x00, 0x00, 0xe0, 0xfe,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0xc5, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, 0x00, 0x85, 0x0c, 0x00,
                                0xc7, 0x83, 0x00, 0x03, 0, 0, kStartupVector, 0x06, 0x0c, 0x00,
                                0xb9};                                      // MOV ECX,work
  imm(bsp, work, 4);
  bsp.insert(bsp.end(), {0xff, 0xc9, 0x75, 0xfc});                          // l: DEC ECX; JNZ l
  bsp.insert(bsp.end(), {0xc7, 0x04, 0x25});                                // MOV DWORD [lock],0
  imm(bsp, loop == Loop::IndirectRedirect ? kPointer : kLock, 4);
  imm(bsp, loop == Loop::IndirectRedirect ? kScratch : 0, 4);
  bsp.push_back(0xf4);                                                      // HLT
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
  imm(ap, kLock, 4);
  ap.push_back(0xe9);
  {
    std::vector<std::uint8_t> jump;
    imm(jump, std::uint32_t(kApCode - (base + ap.size() + 4)), 4);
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

struct Session {
  PcMachine pc{4U << 20, 64U << 20};
  std::unique_ptr<PcMotherboardC06> board;
  Session(Loop loop, std::uint32_t work, bool causal) {
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(pc.cpu.is_long_mode() && pc.cpu.halted && !pc.cpu.fault, "long64 fixture");
    pc.enable_boot_acceleration();
    pc.cpu.enable_page_translation_cache();
    install(pc, loop, work);
    board.reset(new PcMotherboardC06(pc, nullptr, {}, 0, {}, nullptr, {1, 2}));
    board->enable_active_clock({}, PcMotherboardC06::ClockStart::Guest32Or64);
    board->enable_threaded_smp(2);
    board->set_causal_wait(causal);
  }
  // Runs until both processors have halted. Returns the host time it took.
  double finish(unsigned rounds = 400000) {
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < rounds; ++i) {
      board->run(4096);
      if (const auto* fault = board->faulted_cpu()) throw std::runtime_error(fault->fault->describe());
      if (pc.cpu.halted && board->processors_started() == 2 && std::string(board->processor_state(1)) == "halted")
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    throw std::runtime_error("the machine did not finish: cpu1 " + std::string(board->processor_state(1)) + " at " +
                             std::to_string(board->processor_rip(1)));
  }
};

struct Outcome {
  std::uint64_t ap_steps, ap_rip, bsp_rip, parks, by_cell, described, stores_rejected, told;
  std::uint32_t lock, done;
  double ms;
};
Outcome run(Loop loop, std::uint32_t work, bool causal) {
  Session s(loop, work, causal);
  Outcome o{};
  o.ms = s.finish();
  o.ap_steps = s.board->processor_steps(1);
  o.ap_rip = s.board->processor_rip(1);
  o.bsp_rip = s.board->processor_rip(0);
  o.lock = s.pc.cpu.read32(kLock);
  o.done = s.pc.cpu.read32(kDone);
  const auto totals = s.board->causal_wait_totals();
  o.parks = totals.parks;
  o.by_cell = totals.ended[0];
  o.described = totals.described;
  o.stores_rejected = totals.rejected[static_cast<std::size_t>(Cpu::WaitReject::Stores)];
  o.told = totals.told_by_bridge;
  if (std::getenv("CAUSAL_WAIT_TRACE")) {
    std::cerr << "trace causal=" << causal << " pause_yields=" << s.board->pause_yields() << " parks=" << totals.parks
              << " described=" << totals.described << " ended=";
    for (auto v : totals.ended) std::cerr << v << ' ';
    std::cerr << "rejected=";
    for (auto v : totals.rejected) std::cerr << v << ' ';
    std::cerr << "ap_steps=" << o.ap_steps << " polls=" << totals.polls_parked << "\n";
  }
  require(totals.parked_now == 0, "a processor is still parked after the machine finished");
  require(s.pc.mundo.bridge().live_dependencies() == 0, "a dependency outlived its wait");
  return o;
}

void same_outcome(const Outcome& canonical, const Outcome& causal, const std::string& name) {
  require(canonical.lock == 0 && canonical.done == 0x1234, name + ": the canonical machine did not finish its work");
  require(causal.lock == canonical.lock && causal.done == canonical.done && causal.ap_rip == canonical.ap_rip &&
          causal.bsp_rip == canonical.bsp_rip, name + ": the causal machine ended somewhere else");
}

void waits(Loop loop, const char* name) {
  constexpr std::uint32_t work = 3'000'000;
  const auto canonical = run(loop, work, false), causal = run(loop, work, true);
  same_outcome(canonical, causal, name);
  require(canonical.parks == 0 && canonical.described == 0, std::string(name) + ": the canonical machine described a wait");
  require(causal.parks >= 1 && causal.by_cell >= 1 && causal.told >= 1,
          std::string(name) + ": the wait was not parked and resumed by its cell");
  require(causal.ap_steps * 4 < canonical.ap_steps, std::string(name) + ": the parked processor still spun");
  std::cout << "CAUSAL_WAIT " << name << " ap_steps canonical=" << canonical.ap_steps << " causal=" << causal.ap_steps
            << " parks=" << causal.parks << " host_ms canonical=" << canonical.ms << " causal=" << causal.ms << "\n";
}
}  // namespace

int main() {
  try {
    waits(Loop::Plain, "plain");
    waits(Loop::Counter, "counter");
    waits(Loop::Indirect, "indirect pointer");
    const auto redirected = run(Loop::IndirectRedirect, 3'000'000, true);
    const auto reference = run(Loop::IndirectRedirect, 3'000'000, false);
    require(reference.lock == 1 && reference.done == 0x1234, "canonical pointer redirect did not finish");
    require(redirected.lock == 1 && redirected.done == reference.done && redirected.ap_rip == reference.ap_rip &&
            redirected.bsp_rip == reference.bsp_rip, "the pointer change did not resume the waiter");
    require(redirected.parks && redirected.by_cell && redirected.told,
            "the pointer itself was not a Bridge X dependency");
    const auto moving = run(Loop::Moving, 200'000, true);
    same_outcome(run(Loop::Moving, 200'000, false), moving, "moving");
    require(moving.parks == 0, "a changing address was parked");
    // Released before the waiter can prove anything: it must not be parked on a free lock.
    same_outcome(run(Loop::Plain, 1, false), run(Loop::Plain, 1, true), "early release");
    // A loop that stores is not a wait: never parked, same outcome.
    const auto storing = run(Loop::Storing, 200'000, true);
    same_outcome(run(Loop::Storing, 200'000, false), storing, "storing");
    require(storing.parks == 0 && storing.stores_rejected > 0, "a loop that stores was treated as a wait");
    std::cout << "CAUSAL_WAIT_BOARD_PASS {\"checks\":" << checks << "}\n";
  } catch (const std::exception& e) {
    std::cerr << "CAUSAL_WAIT_BOARD_FAIL " << e.what() << "\n";
    return 1;
  }
}
