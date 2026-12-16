// Laplace 11, memory: the composed law of a loop that reads and stores
// memory, against the processor.
//
// No loop here is recognised by its shape. Each instruction Ether decodes
// states its law, memory accesses included; the law of the block is their
// composition; the plan reads in it which stores fill a region, which copy
// one and which reads stay put, and the processor makes those regions
// effective in its own memory. So the tests build loops the engine has never
// seen, over mappings chosen to break a careless region (scattered 4 KiB
// frames, entries not present or with their accessed and dirty bits clear,
// two addresses for one frame, source over destination, the loop's own
// bytes) and require the same registers, flags, RIP, retired instructions,
// fault and memory, page tables included, as running one instruction at a
// time.
#include "../pc_machine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
namespace arm64 = cosmic_pc::ether_arm64;
namespace laws = cosmic_pc::ether_laws;
namespace lp = mundo_x::laplace;

constexpr std::uint64_t kMiB = 1ULL << 20, kPage = 4096;
constexpr std::uint64_t kRam = 32 * kMiB, kCode = 0xa000, kStack = 0x19000;
constexpr std::uint64_t kDirectory = 0x3000;            // the fixture's page directory: 2 MiB entries
constexpr std::uint64_t kTable = 0x7000;                // a page table for 4 KiB mappings
constexpr std::uint64_t kSmallSlot = 12;
constexpr std::uint64_t kSmall = kSmallSlot << 21;      // 2 MiB of addresses mapped page by page by kTable
constexpr std::uint64_t kLarge = 20 * kMiB;             // 2 MiB mapped by one large page
constexpr std::uint64_t kPool = 4 * kMiB, kPoolPages = 1024;  // the frames behind kTable; also mapped at their own address
constexpr std::uint64_t kOperands = kLarge + 3 * kMiB / 2;    // values some loops read every round; no loop stores here
std::uint64_t checks = 0;

void require(bool condition, const std::string& problem) {
  ++checks;
  if (!condition) throw std::runtime_error(problem);
}
struct Random {
  std::uint64_t state;
  std::uint64_t next() noexcept {
    state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
    return state * 0x2545f4914f6cdd1dULL;
  }
  std::uint64_t below(std::uint64_t bound) noexcept { return next() % bound; }
  bool chance(unsigned percent) noexcept { return below(100) < percent; }
};
using Bytes = std::vector<std::uint8_t>;
enum { rax = 0, rcx = 1, rdx = 2, rbx = 3, rsp = 4, rbp = 5, rsi = 6, rdi = 7, r8 = 8, r9 = 9, r10 = 10, r11 = 11,
       r12 = 12, r13 = 13, r14 = 14, r15 = 15 };

// A small assembler for the forms Ether decodes, with memory operands [base + index*2^scale + disp8].
struct Asm {
  Bytes out;
  unsigned count = 0;
  static constexpr int none = -1;
  void operand(unsigned width, unsigned opcode, unsigned reg, unsigned base, int index, unsigned scale, int disp) {
    if (width == 2) out.push_back(0x66);
    const auto rex = std::uint8_t(0x40 | (width == 8 ? 8 : 0) | (reg >= 8 ? 4 : 0) | (index >= 8 ? 2 : 0) | (base >= 8 ? 1 : 0));
    if (rex != 0x40 || width == 1) out.push_back(rex);
    out.push_back(std::uint8_t(opcode));
    const bool sib = index != none || (base & 7) == 4;
    out.push_back(std::uint8_t(0x40 | ((reg & 7) << 3) | (sib ? 4 : (base & 7))));
    if (sib) out.push_back(std::uint8_t((scale << 6) | ((index == none ? 4 : index & 7) << 3) | (base & 7)));
    out.push_back(std::uint8_t(disp));
    ++count;
  }
  void store(unsigned width, unsigned base, int index, unsigned scale, int disp, unsigned reg) {
    operand(width, width == 1 ? 0x88 : 0x89, reg, base, index, scale, disp);
  }
  void load(unsigned width, unsigned reg, unsigned base, int index, unsigned scale, int disp) {
    operand(width, width == 1 ? 0x8a : 0x8b, reg, base, index, scale, disp);
  }
  // cmp reg, [mem]; add reg, [mem]
  void cmp_memory(unsigned reg, unsigned base, int disp) { operand(8, 0x3b, reg, base, none, 0, disp); }
  void add_memory(unsigned reg, unsigned base, int disp) { operand(8, 0x03, reg, base, none, 0, disp); }
  void lea(unsigned reg, unsigned base, int disp) { operand(8, 0x8d, reg, base, none, 0, disp); }
  void rex(bool wide, unsigned reg, unsigned rm) {
    const auto prefix = std::uint8_t(0x40 | (wide ? 8 : 0) | (reg >= 8 ? 4 : 0) | (rm >= 8 ? 1 : 0));
    if (prefix != 0x40) out.push_back(prefix);
  }
  void modrm(unsigned reg, unsigned rm) { out.push_back(std::uint8_t(0xc0 | ((reg & 7) << 3) | (rm & 7))); }
  // opcode r/m,reg  (01 add, 29 sub, 31 xor, 39 cmp, 89 mov)
  void rr(unsigned opcode, unsigned destination, unsigned source) {
    rex(true, source, destination); out.push_back(std::uint8_t(opcode)); modrm(source, destination); ++count;
  }
  // 83 /group ib  (0 add, 5 sub)
  void ri(unsigned group, unsigned destination, int value) {
    rex(true, 0, destination); out.push_back(0x83); modrm(group, destination); out.push_back(std::uint8_t(value)); ++count;
  }
  void dec(unsigned reg) { rex(true, 0, reg); out.push_back(0xff); modrm(1, reg); ++count; }
  // imul destination, source, imm8
  void imul(unsigned destination, unsigned source, int value) {
    rex(true, destination, source); out.push_back(0x6b); modrm(destination, source); out.push_back(std::uint8_t(value)); ++count;
  }
  void jcc_back(unsigned condition) {
    out.push_back(std::uint8_t(0x70 | condition));
    out.push_back(std::uint8_t(0 - (out.size() + 1)));
    ++count;
  }
};

// One machine: long mode, all RAM mapped at its own address by 2 MiB pages,
// and one 2 MiB slot mapped frame by frame through a table the tests rewrite.
struct Guest {
  PcMachine pc{kRam};
  Cpu& cpu = pc.cpu;
  explicit Guest(bool composer) {
    cpu.memory.configure_seeded_field(0x5eed2026, kMiB, true);
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
    cpu.halted = false;
    cpu.enable_page_translation_cache();
    cpu.set_law_composer(composer);
    cpu.set_memory_law_examine_pace(0);  // every loop is examined on its first backedge; the last seed runs at the real pace
    pc.enable_boot_acceleration();
    for (std::uint64_t i = 1; i < kRam >> 21; ++i) cpu.write64(kDirectory + 8 * i, (i << 21) | 0xe3);
    for (std::uint64_t i = 0; i < 512; ++i) cpu.write64(kTable + 8 * i, ((kPool + i * kPage)) | 0x63);
    cpu.write64(kDirectory + 8 * kSmallSlot, kTable | 0x23);
  }
};
// The same write in both machines.
struct Pair {
  Guest fast{true}, slow{false};
  template <class Action>
  void both(Action&& action) {
    action(fast);
    action(slow);
  }
  void write(std::uint64_t address, const std::uint8_t* data, std::size_t bytes) {
    both([&](Guest& guest) { guest.cpu.memory.write_block(address, data, bytes); });
  }
  void fill(std::uint64_t address, std::uint8_t value, std::size_t bytes) {
    both([&](Guest& guest) { guest.cpu.memory.fill(address, value, bytes); });
  }
  void entry(unsigned index, std::uint64_t value) {
    both([&](Guest& guest) { guest.cpu.write64(kTable + 8 * index, value); });
  }
  // Different histories for the memory: dense bytes, a few changed bytes, pages under a rule, seeded content.
  void scramble(Random& random, std::uint64_t address, std::uint64_t pages) {
    std::vector<std::uint8_t> block(kPage);
    for (std::uint64_t page = 0; page < pages; ++page) {
      const auto at = address + page * kPage;
      switch (random.below(5)) {
        case 0:
          for (auto& byte : block) byte = std::uint8_t(random.next());
          write(at, block.data(), kPage);
          break;
        case 1: for (unsigned i = 0; i < 16; ++i) block[i] = std::uint8_t(random.next());
                write(at + random.below(kPage - 16), block.data(), 16); break;
        case 2: fill(at, 0, kPage); break;
        case 3: fill(at, std::uint8_t(random.next()), kPage); break;
        default: break;
      }
    }
  }
};

struct Outcome {
  std::array<std::uint64_t, 16> regs{};
  std::uint64_t rip = 0, steps = 0, cr2 = 0;
  std::uint32_t flags = 0;
  bool halted = false, faulted = false;
  bool operator==(const Outcome& o) const {
    return regs == o.regs && rip == o.rip && steps == o.steps && cr2 == o.cr2 && flags == o.flags &&
        halted == o.halted && faulted == o.faulted;
  }
};
Outcome capture(const Cpu& cpu, std::uint64_t start) {
  return {cpu.regs, cpu.eip, cpu.instructions - start, cpu.cr2, cpu.eflags, cpu.halted, bool(cpu.fault)};
}
std::string describe(const Bytes& code, const Outcome& a, const Outcome& b) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string text = " code=";
  for (const auto byte : code) { text += digits[byte >> 4]; text += digits[byte & 15]; }
  text += " rip=" + std::to_string(a.rip) + "/" + std::to_string(b.rip) + " steps=" + std::to_string(a.steps) + "/" +
      std::to_string(b.steps) + " flags=" + std::to_string(a.flags) + "/" + std::to_string(b.flags) + " fault=" +
      std::to_string(a.faulted) + "/" + std::to_string(b.faulted) + " cr2=" + std::to_string(a.cr2) + "/" + std::to_string(b.cr2);
  for (unsigned i = 0; i < 16; ++i)
    if (a.regs[i] != b.regs[i]) text += " r" + std::to_string(i) + "=" + std::to_string(a.regs[i]) + "/" + std::to_string(b.regs[i]);
  return text;
}
// Everything a loop of these tests can reach: tables, code and stack; the frames; the large page.
struct Range { std::uint64_t address, bytes; };
constexpr Range kCompared[]{{0x1000, 0x1f000}, {kPool, kPoolPages * kPage}, {kLarge, 2 * kMiB}};
void same_memory(Pair& pair, const std::string& what) {
  static std::vector<std::uint8_t> a(4 * kMiB), b(4 * kMiB);
  for (const auto& range : kCompared) {
    pair.fast.cpu.memory.read_block(range.address, a.data(), range.bytes);
    pair.slow.cpu.memory.read_block(range.address, b.data(), range.bytes);
    if (std::memcmp(a.data(), b.data(), range.bytes) == 0) { ++checks; continue; }
    std::uint64_t at = 0;
    while (a[at] == b[at]) ++at;
    require(false, what + ": memory differs at " + std::to_string(range.address + at) + " (" +
                       std::to_string(a[at]) + " against " + std::to_string(b[at]) + ")");
  }
}

struct Program {
  Bytes code;         // the loop, then HLT
  unsigned count = 0; // instructions of one round
  std::array<std::uint64_t, 16> regs{};
};
struct Result {
  Outcome outcome;
  Cpu::EvolutionStats gained;  // what the law added in this run
  std::uint64_t batches = 0, largest = 0;
};
// Runs the program in both machines: one instruction at a time in one, with the law asked at every loop head in the other.
// With `dispatch`, the second machine runs through the machine's own loop instead, where the law is one
// operator among all the others.
Result run(Pair& pair, const Program& program, std::uint64_t address, unsigned budget, const std::string& what,
           std::uint64_t cap = 400'000, bool dispatch = false) {
  pair.both([&](Guest& guest) {
    auto& cpu = guest.cpu;
    cpu.memory.write_block(address, program.code.data(), program.code.size());
    cpu.regs = program.regs;
    cpu.regs[Cpu::ESP] = kStack;
    cpu.eflags = 2;
    cpu.eip = address;
    cpu.halted = false;
  });
  auto& slow = pair.slow.cpu;
  auto& fast = pair.fast.cpu;
  const auto slow_start = slow.instructions, fast_start = fast.instructions;
  const auto slow_families = slow.scalar_families();
  const auto fast_families = fast.scalar_families();
  const auto fast_batch = fast.batch_families().retired;
  const auto fast_translated = fast.translated_families().retired;
  while (!slow.halted && !slow.fault && slow.instructions - slow_start < cap) slow.step();
  const auto reference = capture(slow, slow_start);

  Result result;
  const auto before = fast.evolution_stats();
  if (dispatch) {
    require(reference.halted || reference.faulted, what + ": the reference did not finish");
    for (unsigned turn = 0; !fast.halted && !fast.fault && turn < 1'000'000; ++turn)
      pair.fast.pc.run(std::max(budget, 2U));
  }
  // To the same count; and where the reference faulted, on into the instruction that must fault here too.
  while (!fast.halted && !fast.fault && fast.instructions - fast_start < reference.steps + reference.faulted) {
    if (fast.memory_law_candidate() && fast.instructions - fast_start < reference.steps) {
      const auto regs = fast.regs;
      const auto at = fast.instructions;
      // The grant is the caller's, whatever the reference went on to do: a law that runs past the
      // point where the reference stopped must show. Only a reference cut by the cap bounds it.
      const auto left = reference.steps - (fast.instructions - fast_start);
      const auto grant = reference.halted || reference.faulted ? budget : unsigned(std::min<std::uint64_t>(budget, left));
      if (const auto steps = fast.try_memory_law_batch(grant)) {
        require(steps <= grant && fast.instructions - at == steps, what + ": a batch retired more than its grant");
        ++result.batches;
        result.largest = std::max<std::uint64_t>(result.largest, steps);
        continue;
      }
      require(fast.regs == regs && fast.instructions == at, what + ": a declined law changed the processor");
    }
    fast.step();
  }
  result.outcome = capture(fast, fast_start);
  const auto& after = fast.evolution_stats();
  result.gained.composed_batches = after.composed_batches - before.composed_batches;
  result.gained.composed_steps = after.composed_steps - before.composed_steps;
  result.gained.memory_batches = after.memory_batches - before.memory_batches;
  result.gained.memory_steps = after.memory_steps - before.memory_steps;
  result.gained.memory_scan_steps = after.memory_scan_steps - before.memory_scan_steps;
  result.gained.memory_multi_sum_steps = after.memory_multi_sum_steps - before.memory_multi_sum_steps;
  result.gained.memory_rule_sum_steps = after.memory_rule_sum_steps - before.memory_rule_sum_steps;
  result.gained.ordered_memory_steps = after.ordered_memory_steps - before.ordered_memory_steps;
  for (unsigned i = 0; i < after.memory_family_retired.size(); ++i) {
    result.gained.memory_family_retired[i] = after.memory_family_retired[i] - before.memory_family_retired[i];
    result.gained.memory_family_projected[i] = after.memory_family_projected[i] - before.memory_family_projected[i];
    result.gained.memory_family_closed[i] = after.memory_family_closed[i] - before.memory_family_closed[i];
  }
  for (unsigned i = 0; i < after.few_rounds_retired.size(); ++i)
    result.gained.few_rounds_retired[i] = after.few_rounds_retired[i] - before.few_rounds_retired[i];
  for (const auto field : {&Cpu::EvolutionStats::nonaffine_exit_work, &Cpu::EvolutionStats::outside_domain_work}) {
    for (const auto route : {&Cpu::ObservedPlanWork::ordered, &Cpu::ObservedPlanWork::scalar,
                             &Cpu::ObservedPlanWork::decoded, &Cpu::ObservedPlanWork::translated})
      (result.gained.*field).*route = (after.*field).*route - (before.*field).*route;
  }
  result.gained.data_search_steps = after.data_search_steps - before.data_search_steps;
  result.gained.fixed_word_rmw_steps = after.fixed_word_rmw_steps - before.fixed_word_rmw_steps;
  result.gained.data_search_rule_steps = after.data_search_rule_steps - before.data_search_rule_steps;
  result.gained.ordered_register_steps = after.ordered_register_steps - before.ordered_register_steps;
  result.gained.memory_regions = after.memory_regions - before.memory_regions;
  result.gained.memory_fill_bytes = after.memory_fill_bytes - before.memory_fill_bytes;
  result.gained.memory_copy_bytes = after.memory_copy_bytes - before.memory_copy_bytes;
  result.gained.ordered_gapped_store_steps = after.ordered_gapped_store_steps - before.ordered_gapped_store_steps;
  result.gained.ordered_overlap_copy_steps = after.ordered_overlap_copy_steps - before.ordered_overlap_copy_steps;
  result.gained.ordered_layout_witnessed_steps = after.ordered_layout_witnessed_steps - before.ordered_layout_witnessed_steps;
  result.gained.memory_whole_pages = after.memory_whole_pages - before.memory_whole_pages;
  require(result.outcome == reference, what + ": differs from single steps:" + describe(program.code, result.outcome, reference));
  const auto translated = fast.translated_families().retired;
  for (unsigned i = 0; i < slow_families.size(); ++i) {
    const auto scalar = slow.scalar_families()[i] - slow_families[i];
    const auto observed = fast.scalar_families()[i] - fast_families[i] +
        fast.batch_families().retired[i] - fast_batch[i] + translated[i] - fast_translated[i];
    require(observed == scalar, what + ": retired instruction family " +
        cosmic_pc::retirement::ids[i] + " differs from scalar " + std::to_string(observed) + "/" + std::to_string(scalar));
  }
  same_memory(pair, what);
  return result;
}
// After a fault the machines are not reused.
void renew(std::unique_ptr<Pair>& pair) { pair = std::make_unique<Pair>(); }

Program finish(Asm& a) {
  Program program;
  program.count = a.count;
  program.code = a.out;
  program.code.push_back(0xf4);
  return program;
}

// Loops nobody wrote a recogniser for, each resolved whole by its composed law.
void deduced() {
  struct Case {
    const char* name;
    Program program;
    // Bytes the law must have moved. The first round enters the loop and the last sets
    // the flags: both run as written, and the law stands for the rounds between.
    std::uint64_t fill = 0, copy = 0;
  };
  std::vector<Case> cases;
  constexpr std::uint64_t rounds = 20'000;
  { Asm a; a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(0, rdi, 8); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kLarge + 64; p.regs[rax] = 0x1122334455667788ULL; p.regs[rcx] = rounds;
    cases.push_back({"a quadword stored along an advancing pointer", p, (rounds - 2) * 8, 0}); }
  { Asm a; a.store(4, rdi, Asm::none, 0, 0, rax); a.store(4, rdi, Asm::none, 0, 4, rbx); a.store(8, rdi, Asm::none, 0, 8, rdx);
    a.ri(0, rdi, 16); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kSmall + 24; p.regs[rax] = 0xaabbccdd; p.regs[rbx] = 0x01020304; p.regs[rdx] = ~0ULL / 7;
    p.regs[rcx] = rounds;
    cases.push_back({"three stores of two widths that tile sixteen bytes, over scattered frames", p, (rounds - 2) * 16, 0}); }
  { Asm a; a.ri(5, rdi, 8); a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kLarge + kMiB; p.regs[rax] = 0x0f0e0d0c0b0a0908ULL; p.regs[rcx] = rounds;
    cases.push_back({"a store along a pointer that goes down", p, (rounds - 2) * 8, 0}); }
  { Asm a; a.store(8, rdi, rcx, 3, 0, rax); a.ri(0, rcx, 1); a.rr(0x39, rcx, rdx); a.jcc_back(2);
    auto p = finish(a); p.regs[rdi] = kLarge + 4096; p.regs[rax] = 0; p.regs[rcx] = 5; p.regs[rdx] = 5 + rounds;
    cases.push_back({"zero stored through an index that counts up to a bound", p, (rounds - 2) * 8, 0}); }
  { Asm a; a.store(1, rdi, Asm::none, 0, 0, rax); a.ri(0, rdi, 1); a.rr(0x39, rdi, r9); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kSmall + 100; p.regs[rax] = 0x5a; p.regs[r9] = kSmall + 100 + rounds;
    cases.push_back({"a byte stored until the pointer meets an end", p, rounds - 2, 0}); }
  { Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(0, rsi, 8); a.ri(0, rdi, 8);
    a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kSmall + 8; p.regs[rdi] = kLarge + 16; p.regs[rcx] = rounds;
    cases.push_back({"a quadword read and stored elsewhere: a copy", p, 0, (rounds - 2) * 8}); }
  { Asm a; a.load(4, rax, rsi, rcx, 2, 0); a.load(4, rbx, rsi, rcx, 2, 4); a.store(4, rdi, rcx, 2, 0, rax);
    a.store(4, rdi, rcx, 2, 4, rbx); a.ri(0, rcx, 2); a.rr(0x39, rcx, rdx); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kLarge + 12; p.regs[rdi] = kSmall + 4; p.regs[rcx] = 0; p.regs[rdx] = 2 * rounds;
    cases.push_back({"two doublewords copied through one index", p, 0, (rounds - 2) * 8}); }
  { Asm a; a.ri(5, rsi, 1); a.ri(5, rdi, 1); a.load(1, rax, rsi, Asm::none, 0, 0); a.store(1, rdi, Asm::none, 0, 0, rax);
    a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kLarge + 100'000; p.regs[rdi] = kSmall + 90'000; p.regs[rcx] = rounds;
    cases.push_back({"bytes copied from the top down", p, 0, rounds - 2}); }
  { Asm a; a.rr(0x01, rax, rbx); a.ri(0, rcx, 1); a.cmp_memory(rcx, r8, 0); a.jcc_back(2);
    auto p = finish(a); p.regs[rax] = 3; p.regs[rbx] = 5; p.regs[rcx] = 0; p.regs[r8] = kOperands;
    cases.push_back({"a count up to a bound that lives in memory", p, 0, 0}); }
  { Asm a; a.add_memory(rax, r8, 8); a.store(8, rdi, Asm::none, 0, 0, rbx); a.ri(0, rdi, 8); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rax] = 1; p.regs[rbx] = 0x7777; p.regs[rcx] = rounds; p.regs[r8] = kOperands;
    p.regs[rdi] = kLarge + kMiB;
    cases.push_back({"a sum of a value that stays in memory beside a fill", p, (rounds - 2) * 8, 0}); }

  // Registers alone, but two of Ether's blocks: it ends a block at a multiplication. One loop, one law.
  { Asm a; a.imul(rax, rax, 3); a.ri(0, rax, 1); a.rr(0x01, rbx, rax); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rax] = 7; p.regs[rbx] = 11; p.regs[rcx] = rounds;
    cases.push_back({"A = 3A + 1 and B = B + A across a block cut, no memory", p, 0, 0}); }

  Pair pair;
  Random random{0x51};
  pair.scramble(random, kPool, kPoolPages);
  pair.scramble(random, kLarge, 512);
  // The bound the ninth loop reads, and the addend of the tenth.
  const std::uint64_t in_memory[2]{rounds, 0x100000001ULL};
  pair.write(kOperands, reinterpret_cast<const std::uint8_t*>(in_memory), sizeof(in_memory));
  unsigned index = 0;
  for (const auto& item : cases) {
    const auto result = run(pair, item.program, kCode + 64 * index++, 1U << 30, item.name);
    const auto retired = result.outcome.steps;
    require(result.outcome.halted, std::string("the loop did not reach its exit: ") + item.name);
    const auto by_law = result.gained.memory_steps + result.gained.composed_steps;
    require(result.gained.memory_batches + result.gained.composed_batches >= 1 && by_law + 3 * item.program.count >= retired,
            std::string("the composed law did not resolve: ") + item.name + " (" + std::to_string(by_law) + " of " +
                std::to_string(retired) + ")");
    require(result.gained.memory_fill_bytes == item.fill && result.gained.memory_copy_bytes == item.copy,
            std::string("the regions are not the ones the loop writes: ") + item.name + " (filled " +
                std::to_string(result.gained.memory_fill_bytes) + ", copied " +
                std::to_string(result.gained.memory_copy_bytes) + ")");
    std::cout << "MEMORY_LAW_DEDUCED " << item.name << ": " << retired << " instructions, "
              << by_law << " resolved by the composed law, filled " << result.gained.memory_fill_bytes
              << " copied " << result.gained.memory_copy_bytes << " bytes\n";
  }
}

// Two independent sum recurrences share a horizon. Both streams must be
// admissible before either result can be published.
void independent_memory_accumulators() {
  auto program = [](unsigned width_a, unsigned width_b, int dir_a, int dir_b, bool shared, unsigned rounds) {
    Asm a;
    a.operand(width_a, 0x03, rax, rsi, Asm::none, 0, 0);
    a.operand(width_b, 0x03, rbx, shared ? rsi : rdi, Asm::none, 0, 0);
    a.ri(0, rsi, dir_a * int(width_a));
    if (!shared) a.ri(0, rdi, dir_b * int(width_b));
    a.dec(rcx); a.jcc_back(5);
    auto p = finish(a);
    p.regs[rax] = UINT64_MAX - 17; p.regs[rbx] = 0xdeadbeef00000029ULL;
    p.regs[rcx] = rounds;
    p.regs[rsi] = kSmall + 3 + (dir_a < 0 ? (rounds-1) * width_a : 0);
    p.regs[rdi] = kSmall + 8 * kPage + 1 + (dir_b < 0 ? (rounds-1) * width_b : 0);
    return p;
  };
  auto pair = std::make_unique<Pair>();
  Random random{0x51b2c};
  Bytes dense(2 * kPage);
  for (auto& v : dense) v = std::uint8_t(random.next());
  pair->write(kPool, dense.data(), dense.size());
  pair->write(kPool + 8 * kPage, dense.data(), dense.size());
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned wa = i & 1 ? 4 : 8, wb = i & 2 ? 4 : 8;
    const unsigned rounds = 513 + random.below(300);
    const bool shared = i == 0 || i == 15;
    const auto p = program(wa, wb, i & 4 ? -1 : 1, i & 8 ? -1 : 1, shared, rounds);
    const auto result = run(*pair, p, kCode, 4096, "two independent sums of dense streams");
    require(result.gained.memory_scan_steps && result.gained.memory_scan_steps == result.gained.memory_multi_sum_steps &&
            !result.gained.ordered_memory_steps &&
            !result.gained.memory_rule_sum_steps && result.gained.memory_family_retired[0] == (rounds-1)*p.count,
            "two moving sums failed to use a region or counted a loop twice");
  }
#if defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
  const auto set_rule = [&](unsigned page) {
    pair->both([&](Guest& g) {
      require(g.cpu.memory.try_fill_repeating_page(kPool + kPage * page, 0xa713c9459de2387bULL ^ page),
              "two-sum QRAM fixture");
    });
  };
  // The second scan uses a rule. The dense first scan still makes the whole
  // operation a walk. The opposite stream order must agree.
  auto p = program(8, 4, 1, -1, false, 781);
  for (unsigned page : {8U, 9U}) set_rule(page);
  auto mixed = run(*pair, p, kCode, 4096, "dense first and QRAM second");
  require(mixed.gained.memory_scan_steps && !mixed.gained.memory_rule_sum_steps, "mixed sums reported a closed form");
  for (unsigned page : {0U, 1U}) set_rule(page);
  auto ruled = run(*pair, p, kCode, 4096, "two QRAM streams");
  require(ruled.gained.memory_rule_sum_steps && !ruled.gained.memory_scan_steps &&
          ruled.gained.memory_rule_sum_steps == ruled.gained.memory_multi_sum_steps, "closed sums with two rules were not credited");
  pair->write(kPool + 8 * kPage, dense.data(), dense.size());
  mixed = run(*pair, p, kCode, 4096, "QRAM first and dense second");
  require(mixed.gained.memory_scan_steps && !mixed.gained.memory_rule_sum_steps, "mixed sums reported a closed form");
#endif
  // The ranges pass admission, but the memory owner cannot complete the
  // second reduction. Even the first accumulator and the address registers
  // must still be untouched on refusal.
  {
    struct FailsSecondSum : lp::Plan::NoMemory {
      unsigned calls = 0;
      unsigned admit(const lp::Plan::Span*, unsigned, unsigned rounds) const { return rounds; }
      bool load(std::uint64_t, unsigned, std::uint64_t& value) const { value = 123; return true; }
      bool sum_words(const lp::Plan::Region&, unsigned, std::uint64_t& amount) {
        amount = 0x123456789ULL;
        return ++calls < 2;
      }
    } memory;
    const auto p = program(8, 4, 1, -1, false, 3000);
    const auto loop = laws::decode_loop(p.code.data(), unsigned(p.code.size()-1), kCode);
    const auto plan = lp::Plan::compile(laws::loop_law(loop));
    auto after = p.regs;
    auto cause = lp::Plan::Decline::None;
    const auto rounds = laws::resolve_registers_and_memory(plan, p.regs.data(), after, memory, 3000, 4, &cause, 24);
    require(!rounds && cause == lp::Plan::Decline::Unreadable && memory.calls == 2 && after == p.regs,
            "second sum refusal published a partial register update");
  }
  // The second stream faults after a valid prefix. The first accumulator's
  // instruction before that precise fault must be visible in the scalar tail.
  auto interrupted = program(4, 8, 1, 1, false, 1800);
  interrupted.regs[rdi] = kSmall + 8 * kPage;
  pair->entry(9, 0);
  const auto fault = run(*pair, interrupted, kCode, 16384, "second sum reaches absent page");
  require(fault.outcome.faulted && fault.gained.memory_steps && !fault.gained.ordered_memory_steps,
          "two-stream prefix failed to stop at second stream guard");
  std::cout << "INDEPENDENT_MEMORY_SUMS_PASS random_pairs=16 mixed_orders=2 second_stream_fault=1\n";
}

void memory_accumulators() {
  independent_memory_accumulators();
  Random random{0x538ac5};
  const auto program = [](std::uint64_t begin, unsigned rounds, int stride) {
    Asm a;
    a.operand(unsigned(std::abs(stride)), 0x03, rax, rsi, Asm::none, 0, 0);
    a.ri(0, rsi, stride);
    a.dec(rcx);
    a.jcc_back(5);
    auto p = finish(a);
    p.regs[rax] = UINT64_MAX - 2;
    p.regs[rsi] = begin;
    p.regs[rcx] = rounds;
    return p;
  };
  auto pair = std::make_unique<Pair>();
  pair->scramble(random, kPool, 16);
  for (unsigned i = 0; i < 16; ++i) pair->entry(i, (kPool + (15 - i) * kPage) | 0x63);
  for (unsigned i = 0; i < 24; ++i) {
    const unsigned rounds = 1024 + random.below(2048);
    const unsigned width = i & 2 ? 4 : 8;
    const auto low = kSmall + width * random.below(512);
    const int stride = i % 2 ? -int(width) : int(width);
    const auto start = stride < 0 ? low + width * (rounds - 1) : low;
    const auto result = run(*pair, program(start, rounds, stride), kCode, 1U << 30, "aligned sum", 100'000, i % 2);
    const auto sums = result.gained.memory_scan_steps + result.gained.memory_rule_sum_steps;
    require(sums >= (rounds - 2) * 4, "sum did not process its region");
    require(sums == result.gained.memory_steps && !result.gained.memory_multi_sum_steps, "sum retirement counted twice");
  }
  // Each phase crosses a guest page boundary into an unrelated physical frame.
  // The accumulator and the canonical final flags are checked against step().
  for (const int stride : {4, -4, 8, -8}) {
    const unsigned width = unsigned(std::abs(stride));
    for (unsigned offset = 1; offset < width; ++offset) {
      const unsigned rounds = 1100 + random.below(100);
      const auto low = kSmall + width * random.below(120) + offset;
      const auto begin = stride < 0 ? low + (rounds - 1) * width : low;
      const auto result = run(*pair, program(begin, rounds, stride), kCode, 1U << 30, "unaligned dense sum");
      require(result.gained.memory_family_projected[0] == (rounds - 2) * 4 &&
              result.gained.memory_family_retired[0] == (rounds - 1) * 4,
              "unaligned sum retirement including canonical tail");
    }
  }
  {
    Guest user(true);
    auto& cpu = user.cpu;
    const auto loop = program(kLarge + 3, 1024, 8);
    cpu.memory.write_block(kCode, loop.code.data(), loop.code.size());
    for (auto entry : {0x1000ULL, 0x2000ULL, 0x3000ULL, 0x3000ULL + 8 * (kLarge >> 21)})
      cpu.write64(entry, cpu.read64(entry) | 4);
    cpu.segments[Cpu::CS] |= 3;
    cpu.eip = kCode;
    cpu.regs = loop.regs;
    cpu.eflags = 2;
    cpu.cr0 |= 1U << 18;
    require(cpu.cpl() == 3, "unaligned sum user fixture");
    for (unsigned i = 0; i < loop.count; ++i)
      require(cpu.step() == StepResult::Executed, "user sum first round");
    cpu.eflags |= 1U << 18;
    const auto before = cpu.instructions;
    const auto registers = cpu.regs;
    require(!cpu.try_memory_law_batch(1U << 30) && cpu.instructions == before && cpu.regs == registers,
            "alignment checking must leave the unaligned instruction to its canonical handler");
    cpu.eflags &= ~(1U << 18);
    require(cpu.try_memory_law_batch(1U << 30) > 0, "unaligned user sum with AC clear was rejected");
  }
  auto tiny = run(*pair, program(kSmall, 3, 8), kCode + 512, 1U << 30, "few remaining sum rounds");
  require(tiny.gained.few_rounds_retired[1] == 8 && tiny.gained.memory_family_retired[0] == 8,
          "short sum must count the two retired laps following rejection exactly once");
  for (const int stride : {8, -8}) {
    pair = std::make_unique<Pair>();
    pair->scramble(random, kPool, 8);
    pair->entry(2, 0);
    const auto start = kSmall + (stride < 0 ? 5 : 0) * kPage + 3;
    const auto fault = run(*pair, program(start, 3072, stride), kCode, 1U << 30, "sum approaching absent page");
    require(fault.outcome.faulted && fault.gained.memory_steps > 0, "scan did not stop at the absent page");
  }
#if defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
  pair = std::make_unique<Pair>();
  pair->both([](Guest& guest) {
    require(guest.cpu.memory.try_fill_repeating_page(kPool, 0x5566778811223344ULL), "install rule");
    require(guest.cpu.memory.try_fill_repeating_page(kPool + kPage, 0xf0e1d2c3a5918273ULL), "install second rule");
  });
  for (int stride : {4, -4, 8, -8}) {
    for (unsigned phase = 0; phase < unsigned(std::abs(stride)); ++phase) {
      const auto low = kSmall + 2000 + phase;
      const auto begin = stride > 0 ? low : low + 700 * std::abs(stride);
      const auto ruled = run(*pair, program(begin, 701, stride), kCode, 1U << 30, "sum of repeating rules");
      require(ruled.gained.memory_family_closed[0] == ruled.gained.memory_rule_sum_steps,
            "closed sums must only include actually projected steps, excluding the tail");
      require(ruled.gained.memory_rule_sum_steps > 0 && ruled.gained.memory_scan_steps == 0,
              "a repeating rule had its words visited");
    }
  }
  pair->both([](Guest& guest) { guest.cpu.write32(kPool + 32, 0xdeadbeef); });
  const auto patched = run(*pair, program(kSmall + 3, 1250, 4), kCode, 1U << 30, "sum of rule with correction");
  require(patched.gained.memory_scan_steps > 0 && patched.gained.memory_rule_sum_steps == 0,
          "a changed word inherited closed credit");
#endif
  std::cout << "MEMORY_LAW_ACCUMULATORS_PASS widths=32,64 directions=both ruled_and_dense=1\n";
}

// An equality comparison from the graph can find a stopping word in RAM.
// This includes reverse traversal, either sense of the branch, and exact
// boundaries where looking at the next guest page would fault.
void data_exit_searches() {
  // A load from the same address on every round stays a bound, even when
  // an equality compares it directly. It must keep its original closed plan.
  {
    auto pair = std::make_unique<Pair>();
    Asm a;
    a.cmp_memory(rdi, rsi, 0);
    a.jcc_back(4);
    auto p = finish(a);
    p.regs[rsi] = kOperands;
    p.regs[rdi] = 0x123456789abcdef0ULL;
    pair->both([&](Guest& guest) { guest.cpu.write64(kOperands, p.regs[rdi]); });
    const auto result = run(*pair, p, kCode, 4096, "fixed-address equality bound", 4096);
    require(result.gained.memory_steps > 0 && result.gained.ordered_memory_steps == 0 &&
            result.gained.data_search_steps == 0 && result.gained.data_search_rule_steps == 0,
            "fixed-address equality must keep its closed plan and avoid a search");
  }
  const auto program = [](unsigned width, int stride, bool stop_on_equal, std::uint64_t begin, std::uint64_t key) {
    Asm a;
    a.operand(width, width == 1 ? 0x3a : 0x3b, rax, rsi, Asm::none, 0, 0);
    a.lea(rsi, rsi, stride);
    a.jcc_back(stop_on_equal ? 5 : 4);
    auto p = finish(a);
    p.regs[rax] = key;
    p.regs[rsi] = begin;
    return p;
  };
  auto pair = std::make_unique<Pair>();
  for (unsigned width : {1U, 2U, 4U, 8U}) {
    for (bool forward : {false, true}) {
      const int stride = forward ? int(width) : -int(width);
      const auto origin = forward ? kSmall : kSmall + 2*kPage - width;
      for (bool equal : {false, true}) {
        Bytes data(2*kPage);
        for (unsigned i = 0; i < data.size(); ++i) data[i] = equal ? std::uint8_t(i % 127) : 0xff;
        // Both the stopping word and its neighbor qualify: the first wins.
        const auto steps_to_match = kPage/width + 5;
        const auto target = int(origin - kSmall) + int(steps_to_match) * stride;
        const auto next = target + stride;
        std::fill_n(data.begin()+target, width, equal ? 0xff : 0x11);
        std::fill_n(data.begin()+next, width, equal ? 0xff : 0x22);
        pair->write(kPool, data.data(), data.size());
        const auto res = run(*pair, program(width, stride, equal, origin, UINT64_MAX), kCode, 1U<<20, "dense first match");
        require(res.gained.data_search_steps > 0 && res.gained.data_search_rule_steps == 0,
                "dense first-match result requires an actual admitted search");
        require(res.outcome.regs[rsi] == kSmall + next && res.gained.memory_family_closed[1] == 0,
                "dense first-match stopped on the wrong element or claimed a rule");
      }
#if defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
      const auto needle = UINT64_C(0xffeeddccbbaa9988) & lp::low_mask(8*width);
      pair->both([&](Guest& guest) {
        require(guest.cpu.memory.try_fill_repeating_page(kPool + (forward ? 0 : kPage), 0), "first search rule");
        require(guest.cpu.memory.try_fill_repeating_page(kPool + (forward ? kPage : 0), UINT64_C(0xffeeddccbbaa9988)),
                "second search rule");
      });
      const auto ruled = run(*pair, program(width,stride,true,origin,needle), kCode, 1U<<20, "two search rules");
      require(ruled.gained.data_search_rule_steps > 0 && ruled.gained.data_search_steps == 0 &&
              ruled.gained.memory_family_closed[1] == ruled.gained.data_search_rule_steps, "rule-only search attribution");
#endif
    }
  }
  // A single grant must retire through the first match, with the canonical
  // comparison and branch still owning flags and the physical exit RIP.
  {
    Guest guest(true);
    auto& cpu = guest.cpu;
    const auto p = program(8,8,true,kSmall,7);
    cpu.memory.fill(kPool, 0, kPage);
    cpu.write64(kPool+2048, 7);
    cpu.write64(kPool+2056, 7);
    cpu.memory.write_block(kCode,p.code.data(),p.code.size());
    cpu.regs=p.regs; cpu.eip=kCode; cpu.eflags=2;
    for (unsigned i=0;i<p.count;++i) require(cpu.step() == StepResult::Executed, "establish data backedge");
    const auto steps=cpu.try_memory_law_batch(65536);
    require(steps==256*p.count && cpu.eip==kCode+p.code.size()-1 && cpu.regs[rsi]==kSmall+2056 &&
            cpu.flag(Cpu::ZF), "one data-search dispatch must retire through the first matching word once");
  }
#if defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
  {
    Guest guest(true);
    auto& cpu = guest.cpu;
    const auto p = program(2,2,true,kSmall,0xbbaa);
    require(cpu.memory.try_fill_repeating_page(kPool, 0) &&
            cpu.memory.try_fill_repeating_page(kPool+kPage, UINT64_C(0xffeeddccbbaa9988)),
            "install distinct search rules");
    cpu.memory.write_block(kCode,p.code.data(),p.code.size());
    cpu.regs=p.regs; cpu.eip=kCode; cpu.eflags=2;
    for (unsigned i=0;i<p.count;++i) require(cpu.step()==StepResult::Executed, "establish ruled search");
    const auto steps=cpu.try_memory_law_batch(65536);
    require(steps==(kPage/2+1)*p.count && cpu.regs[rsi]==kSmall+kPage+4 &&
            cpu.eip==kCode+p.code.size()-1 && cpu.flag(Cpu::ZF),
            "one search grant must stop at the matching phase of the second QRAM rule");
  }
#endif
  // The adjacent guest pages deliberately map to distant physical frames.
  // A split load must consult the second mapping even where both are valid.
  pair->entry(1, (kPool+6*kPage) | 0x63);
  pair->fill(kPool+kPage, 0x91, kPage);
  for (unsigned width : {2U, 4U, 8U}) {
    for (unsigned phase = 1; phase < width; ++phase) {
      const auto cross = kSmall + kPage - width + phase;
      Bytes bytes(2*kPage, 0xee);
      std::fill_n(bytes.begin(), kPage, 0x11);
      std::uint64_t needle = 0;
      for (unsigned i = 0; i < width; ++i)
        needle |= std::uint64_t(bytes[cross-kSmall+i]) << (i*8);
      pair->write(kPool, bytes.data(), kPage);
      pair->write(kPool+6*kPage, bytes.data()+kPage, kPage);
      for (bool forward : {false,true}) {
        const auto origin = forward ? kSmall + phase : kSmall + 2*kPage - width + phase;
        const int stride = forward ? int(width) : -int(width);
        const auto res = run(*pair, program(width, stride, true, origin, needle), kCode, 1U<<20,
                             "unaligned match across two physical pages");
        require(res.gained.data_search_steps + res.gained.data_search_rule_steps > 0 &&
                res.outcome.regs[rsi] == cross + stride, "unaligned search did not project through the match");
      }
    }
  }
  {
    Guest user(true);
    auto& cpu = user.cpu;
    const auto loop = program(8, 8, true, kLarge+3, UINT64_MAX);
    cpu.memory.fill(kLarge, 0, 2*kPage);
    cpu.write64(kLarge+kPage+3, UINT64_MAX);
    cpu.memory.write_block(kCode, loop.code.data(), loop.code.size());
    for (auto entry : {0x1000ULL, 0x2000ULL, 0x3000ULL, 0x3000ULL + 8*(kLarge >> 21)})
      cpu.write64(entry, cpu.read64(entry) | 4);
    cpu.segments[Cpu::CS] |= 3;
    cpu.eip = kCode;
    cpu.regs = loop.regs;
    cpu.eflags = 2; cpu.cr0 |= 1U<<18;
    for (unsigned i = 0; i < loop.count; ++i)
      require(cpu.step() == StepResult::Executed, "user search first round");
    cpu.eflags |= 1U<<18;
    const auto before = cpu.instructions;
    const auto regs = cpu.regs;
    require(!cpu.try_memory_law_batch(1U<<20) && cpu.instructions == before && cpu.regs == regs,
            "user search with alignment checking retired a misaligned access");
    cpu.eflags &= ~(1U<<18);
    require(cpu.try_memory_law_batch(1U<<20) > 0, "permitted user search failed to resolve");
  }
  for (bool stop_before_fault : {false,true}) {
    pair = std::make_unique<Pair>();
    pair->fill(kPool,0,kPage);
    pair->entry(1,0);
    if (stop_before_fault) pair->both([](Guest& guest) { guest.cpu.write64(kPool+kPage-13,1); });
    const auto res=run(*pair, program(8,8,true,kSmall+3,1),kCode,1U<<20,"search up to absent page");
    require(res.outcome.faulted == !stop_before_fault && res.gained.memory_steps>0,
            "search lost progress or crossed the first stopping word");
  }
  std::cout << "DATA_EXIT_SEARCH_PASS widths=1,2,4,8 directions=2 polarities=2 checked_rules_and_faults=1\n";
}

void folded_word_updates() {
  auto pair = std::make_unique<Pair>();
  Random random{0xc12a811e};
  pair->scramble(random, kPool, 8);
  std::uint64_t collapsed = 0;
  unsigned cases = 0;
  const auto make = [&](unsigned opcode, bool changing_operand, bool carried, bool backwards_sub) {
    Asm a;
    a.load(8, rax, rsi, Asm::none, 0, 0);
    if (backwards_sub) {
      a.rr(0x89, rdx, rbx); a.rr(0x29, rdx, rax);
      a.store(8, rsi, Asm::none, 0, 0, rdx);
    } else {
      a.rr(opcode, rax, rbx); a.store(8, rsi, Asm::none, 0, 0, rax);
    }
    if (changing_operand) a.ri(0, rbx, 1);
    if (carried) a.rr(0x01, rdx, rax);
    a.dec(rcx); a.jcc_back(5);
    auto p = finish(a);
    p.regs[rsi] = kSmall + 32;
    p.regs[rbx] = random.next();
    return p;
  };
  for (auto opcode : {0x01,0x29,0x31,0x21,0x09}) {
    auto p = make(opcode, false, false, false);
    for (auto rounds : {2048u, 2049u}) {
      p.regs[rcx] = rounds;
      const auto result = run(*pair, p, kCode + 64 * ++cases, 1U << 20, "fixed word recurrence", 100000, true);
      require(result.gained.fixed_word_rmw_steps > 0 &&
              result.gained.fixed_word_rmw_steps == result.gained.memory_family_closed[2] &&
              !result.gained.ordered_memory_steps, "folded word must account only a certified prefix");
      collapsed += result.gained.fixed_word_rmw_steps;
    }
  }
  for (unsigned width : {4u,8u}) {
    Asm a; a.operand(width, 0x01, rbx, rsi, Asm::none, 0, 0); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rcx] = 4097; p.regs[rbx] = ~std::uint64_t{0} - 2; p.regs[rsi] = kSmall + 16;
    const auto result = run(*pair, p, kCode + 64 * ++cases, 1U << 20, "in-place modular word addition");
    require(result.gained.fixed_word_rmw_steps == (p.regs[rcx] - 2) * p.count, "direct RMW lost the last round");
    collapsed += result.gained.fixed_word_rmw_steps;
  }
  // Change permissions after reaching the backedge: the post-translation
  // memory check must reject the entire speculative fold before writing.
  {
    auto p = make(0x01, false, false, false);
    Guest guarded(true);
    auto& cpu = guarded.cpu;
    const auto ip = kCode + 64 * ++cases;
    cpu.memory.write_block(ip, p.code.data(), p.code.size());
    cpu.regs = p.regs; cpu.regs[rcx] = 1024; cpu.eip = ip; cpu.halted = false;
    for (unsigned i = 0; i < p.count; ++i) require(cpu.step() == StepResult::Executed, "prime recurrence backedge");
    const auto before = cpu.read64(kPool + 32);
    const auto retire = cpu.instructions;
    cpu.write64(kTable, kPool | 0x61);
    cpu.cr0 |= 1U << 16; // supervisor write protection
    cpu.memory.invalidate_page_tables();
    require(cpu.memory_law_candidate() && cpu.try_memory_law_batch(1U << 20) == 0 &&
            cpu.read64(kPool + 32) == before && cpu.instructions == retire, "read-only fold committed state");
  }
  for (unsigned hazard = 0; hazard < 4; ++hazard) {
    auto p = make(0x01, hazard == 0, hazard == 1, hazard == 2);
    p.regs[rcx] = 511;
    if (hazard == 3) ++p.regs[rsi];  // unaligned word
    const auto r = run(*pair, p, kCode + 64 * ++cases, 1U << 20, "fixed word declining");
    require(!r.gained.fixed_word_rmw_steps, "unsafe word recurrence folded");
  }
  auto p = make(0x31, false, false, false);
  p.regs[rsi] = kSmall + 2 * kPage - 4; p.regs[rcx] = 511;
  pair->entry(2, 0);
  const auto fault = run(*pair, p, kCode + 64 * ++cases, 1U << 20, "fixed word fault");
  require(fault.outcome.faulted && !fault.gained.fixed_word_rmw_steps, "faulting word folded");
  std::cout << "FIXED_WORD_RMW_PASS cases=" << cases << " projected=" << collapsed << '\n';
}

void ordered_regions() {
  auto pair = std::make_unique<Pair>();
  Random random{0x74629a};
  pair->scramble(random, kPool, 8);
  pair->scramble(random, kLarge, 8);
  const auto check_memory = [&](const Program& program, const char* label, bool dispatch = false) {
    const auto result = run(*pair, program, kCode, 4096, label, 100'000, dispatch);
    require(result.gained.ordered_memory_steps > 0, std::string(label) + ": no ordered memory work retired");
    require(result.gained.ordered_memory_steps == result.gained.memory_steps, std::string(label) + ": retirement mismatch");
    return result;
  };
  // A pointer loaded this round is the next round's address.
  std::array<std::uint64_t, 128> nodes{};
  for (unsigned i = 0; i < nodes.size(); ++i) nodes[i] = kSmall + ((i + 13) % nodes.size()) * 8;
  pair->write(kPool, reinterpret_cast<const std::uint8_t*>(nodes.data()), sizeof(nodes));
  {
    Asm a; a.load(8, rsi, rsi, Asm::none, 0, 0); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kSmall; p.regs[rcx] = 819;
    const auto result = check_memory(p, "dependent pointer chain", true);
    require(result.gained.memory_family_retired[0] >= result.gained.memory_family_projected[0] &&
            result.gained.memory_family_projected[0] == result.gained.memory_steps,
            "linked list must be attributed once to the accumulator/list family");
  }
  // Search progresses until the branch reads its target word.
  {
    Asm a; a.cmp_memory(rax, rsi, 0); a.lea(rsi, rsi, 8); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kSmall; p.regs[rax] = nodes[93];
    const auto result = run(*pair, p, kCode, 4096, "data-dependent search");
    require(result.gained.memory_family_retired == std::array<std::uint64_t, 3>{0, (94 - 1) * 3, 0} &&
            result.gained.memory_family_projected[1] == result.gained.memory_steps,
            "search must credit actual data-exit rounds and canonical tail exactly once");
  }
  // The comparison terminates on the first unequal word from either range.
  {
    std::array<std::uint64_t, 128> comparison = nodes;
    comparison[103] = 0;
    pair->write(kPool + kPage, reinterpret_cast<const std::uint8_t*>(comparison.data()), sizeof(comparison));
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.cmp_memory(rax, rdi, 0);
    a.lea(rsi, rsi, 8); a.lea(rdi, rdi, 8); a.jcc_back(4);
    auto p = finish(a); p.regs[rsi] = kSmall; p.regs[rdi] = kSmall + kPage;
    check_memory(p, "two memory streams compared");
  }
  // Read-modify-write through a changing index; masking wraps it around the table.
  {
    Asm a; a.load(8, rax, rsi, rdx, 3, 0);
    a.rr(0x31, rax, rbx); a.store(8, rsi, rdx, 3, 0, rax);
    a.ri(0, rdx, 5); a.ri(4, rdx, 63); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kSmall + kPage; p.regs[rbx] = random.next();
    // One batch catches an extra store in the canonical tail. Two equal
    // extra XORs in a longer run can cancel, so keep both lengths.
    for (const unsigned rounds : {233, 513}) {
      p.regs[rcx] = rounds;
      const auto result = check_memory(p, "read-operate-write with masked address");
      require(!result.gained.ordered_overlap_copy_steps, "a read-modify-write is not a copy");
      require(result.gained.memory_family_retired == std::array<std::uint64_t, 3>{0, 0, (rounds-1) * p.count},
              "RMW loop must credit projected and canonical steps");
      const auto walked = run(*pair, p, kCode + 512 + rounds, 2, "short grant forces RMW fallback");
      require(walked.gained.memory_family_retired == result.gained.memory_family_retired &&
              walked.gained.memory_family_projected[2] == 0 &&
              walked.gained.few_rounds_retired[1] == walked.gained.memory_family_retired[2],
              "declines and retries must measure actual RMW retirement, once");
    }
  }
  // The upper page is a different linear address for the same physical frame.
  pair->entry(1, kPool | 0x63);
  for (unsigned i = 0; i < 8; ++i) {
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax);
    const int stride = i % 2 ? -8 : 8;
    a.ri(0, rsi, stride); a.ri(0, rdi, stride); a.dec(rcx); a.jcc_back(5);
    const auto low = kSmall + 8 * random.below(32);
    auto p = finish(a); p.regs[rcx] = 125 + random.below(75);
    p.regs[rsi] = stride < 0 ? low + (p.regs[rcx] - 1) * 8 + 8 : low;
    p.regs[rdi] = (i < 4 ? kPage : 0) + (stride < 0 ? p.regs[rsi] - 8 : p.regs[rsi] + 8);
    const auto result = check_memory(p, "overlap in guest or physical addressing");
    require(result.gained.ordered_overlap_copy_steps == result.gained.ordered_memory_steps &&
            !result.gained.ordered_gapped_store_steps &&
            result.gained.ordered_layout_witnessed_steps == result.gained.ordered_overlap_copy_steps,
            "verified physical overlap retired a different projected prefix");
  }
  {
    Asm a; a.store(4, rdi, Asm::none, 0, 0, rax); a.ri(0, rdi, 16); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kLarge; p.regs[rax] = random.next(); p.regs[rcx] = 401;
    const auto result = check_memory(p, "stores with holes");
    require(result.gained.ordered_gapped_store_steps == result.gained.ordered_memory_steps &&
            !result.gained.ordered_overlap_copy_steps &&
            result.gained.ordered_layout_witnessed_steps == result.gained.ordered_gapped_store_steps,
            "verified linear holes retired a different projected prefix");
  }
  // Mixed Boolean/arithmetic recurrence also determines the loop's exit.
  {
    Asm a; a.rr(0x31, rax, rbx); a.ri(0, rax, 1); a.rr(0x39, rax, rdx); a.jcc_back(5);
    auto p = finish(a); p.regs[rbx] = 0x400; p.regs[rdx] = 53 + 0x400;
    const auto result = run(*pair, p, kCode, 4096, "non-affine exit and recurrence");
    require(result.outcome.halted && result.gained.ordered_register_steps > 0, "non-affine register loop stayed canonical");
    const auto& domain = result.gained.outside_domain_work;
    require(domain.ordered == result.gained.ordered_register_steps && !domain.decoded && !domain.translated &&
            domain.scalar == result.outcome.steps - 1 - p.count - domain.ordered &&
            !result.gained.nonaffine_exit_work.ordered && !result.gained.nonaffine_exit_work.scalar,
            "outside-domain work mixed routes or counted an unobserved round");
    const auto short_run = run(*pair, p, kCode + 1000, 2, "short grant for outside-domain loop");
    const auto& canonical = short_run.gained.outside_domain_work;
    require(!canonical.ordered && !canonical.decoded && !canonical.translated &&
            canonical.scalar == short_run.outcome.steps - 1 - p.count,
            "a declined plan counted a projection or lost scalar retirements");
  }
  // Signed TEST/JG stops when the doubled dword reaches its sign bit.
  for (unsigned seed : {0, 1, 7, 8191}) {
    Asm a; a.operand(4, 0x8d, rsi, rsi, rsi, 0, 1);
    a.out.insert(a.out.end(), {0x85, 0xf6}); ++a.count;  // test esi, esi
    a.jcc_back(15);
    auto p = finish(a); p.regs[rsi] = seed | (std::uint64_t{1} << 56);
    const auto result = run(*pair, p, kCode, 4096, "signed exit after logical flags");
    require(result.outcome.halted && result.gained.ordered_register_steps > 0, "TEST/JG exit stayed canonical");
  }
  // The counter is affine, but the low-bit mask in the branch is not.
  {
    Asm a; a.ri(0, rcx, 1); a.rr(0x89, rax, rcx); a.ri(4, rax, 63);
    a.rr(0x85, rax, rax); a.jcc_back(5);
    const auto p = finish(a);
    const auto result = run(*pair, p, kCode + 1200, 4096, "exit uses low six bits of counter");
    const auto& exit = result.gained.nonaffine_exit_work;
    require(result.outcome.halted && exit.ordered && exit.ordered == result.gained.ordered_register_steps &&
            !exit.decoded && !exit.translated && exit.scalar == result.outcome.steps - 1 - p.count - exit.ordered &&
            !result.gained.outside_domain_work.ordered && !result.gained.outside_domain_work.scalar,
            "non-affine exit work mixed routes or double counted its scalar tail");
  }
  // After a dry ordered probe, the next committed dispatch owns its route.
  // Both decoders use the same retirement helper; the native tag must remain
  // distinct from the portable decoded interpreter even for the same code.
  for (bool native : {false, true}) {
    if (native && !Cpu::ether_arm64_host()) continue;
    auto route_pair = std::make_unique<Pair>();
    Asm a; a.ri(0, rcx, 1); a.rr(0x89, rax, rcx); a.ri(4, rax, 63);
    a.rr(0x85, rax, rax); a.jcc_back(5);
    const auto p = finish(a);
    route_pair->both([&](Guest& guest) {
      guest.cpu.memory.write_block(kCode, p.code.data(), p.code.size());
      guest.cpu.eip = kCode;
      guest.cpu.regs[rcx] = 0;
      for (unsigned i = 0; i < a.count; ++i)
        require(guest.cpu.step() == StepResult::Executed, "plan-coverage backedge");
    });
    auto& fast = route_pair->fast.cpu;
    auto& reference = route_pair->slow.cpu;
    fast.enable_ether_arm64_blocks(native);
    const auto initial = fast.evolution_stats().nonaffine_exit_work;
    require(fast.try_memory_law_batch(2) == 0 && fast.try_memory_law_batch(2) == 0,
            "repeated under-budget probe unexpectedly executed");
    unsigned from_decoder = 0, from_scalar = 0;
    while (fast.eip < kCode + a.out.size() && from_decoder + from_scalar < 320) {
      const auto n = native ? fast.try_ether_arm64_block(32) : fast.try_state_vector_batch(32);
      if (!n) {
        require(fast.step() == StepResult::Executed, "unretired decoder fallback");
        ++from_scalar;
      }
      from_decoder += n;
      for (unsigned i = 0; i < (n ? n : 1); ++i)
        require(reference.step() == StepResult::Executed, "plan coverage stepped past the reference loop");
    }
    fast.materialize_ether_flags();
    const auto& measured = fast.evolution_stats().nonaffine_exit_work;
    require(from_decoder && from_decoder + from_scalar == 63 * a.count &&
            measured.ordered == initial.ordered && measured.scalar - initial.scalar == from_scalar &&
            measured.decoded - initial.decoded == (native ? 0 : from_decoder) &&
            measured.translated - initial.translated == (native ? from_decoder : 0) &&
            fast.regs == reference.regs && fast.eip == reference.eip && fast.eflags == reference.eflags,
            "observed loop routed committed work to the wrong decoder");
  }
  // The first round discovers this loop. The next round reaches absent RAM
  // before it retires its load, after the NoDomain plan was already observed.
  {
    auto fault_pair = std::make_unique<Pair>();
    fault_pair->entry(1, 0);
    Asm a; a.rr(0x31, rax, rbx); a.ri(0, rax, 1); a.load(8, r9, rsi, Asm::none, 0, 0);
    a.lea(rsi, rsi, 8); a.rr(0x39, rax, rdx); a.jcc_back(5);
    auto p = finish(a); p.regs[rbx] = 0x400; p.regs[rdx] = 53 + 0x400; p.regs[rsi] = kSmall + kPage - 8;
    const auto result = run(*fault_pair, p, kCode + 1400, 4096, "fault after outside-domain observation");
    const auto& work = result.gained.outside_domain_work;
    require(result.outcome.faulted && !work.ordered && !work.decoded && !work.translated && work.scalar == 2,
            "faulting or unretired instruction credited to the outside-domain plan");
  }
  // An absent page must be reached by a canonical instruction even when the
  // ordered operator staged earlier writes in this same dispatch.
  pair = std::make_unique<Pair>();
  pair->entry(1, 0);
  {
    Asm a; a.store(4, rdi, Asm::none, 0, 0, rax); a.ri(0, rdi, 16); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kSmall; p.regs[rax] = random.next(); p.regs[rcx] = 512;
    const auto result = check_memory(p, "sparse stores before absent page");
    require(result.outcome.faulted, "ordered write suppressed the missing-page fault");
    require(result.gained.ordered_gapped_store_steps == result.gained.ordered_memory_steps &&
            !result.gained.ordered_overlap_copy_steps, "write fault contaminated the committed hole witness");
  }
  // The recurrence keeps this on the ordered route even for disjoint physical
  // ranges. The first round discovers the loop, seven are committed, the
  // ninth is the canonical round. Only that last round sees the +7 overlap.
  pair = std::make_unique<Pair>();
  for (const unsigned distance : {0U, 6U, 7U, 17U}) {
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax);
    a.rr(0x31, r8, rbx); a.ri(0, r8, 1); a.lea(rsi, rsi, 8); a.lea(rdi, rdi, 8); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kLarge; p.regs[rdi] = kLarge + 8 * distance; p.regs[rcx] = 9;
    const auto result = check_memory(p, "copy with bounded committed overlap");
    require(result.gained.ordered_memory_steps == 7 * p.count &&
            result.gained.ordered_overlap_copy_steps == (distance < 7 ? 7 * p.count : 0U) &&
            !result.gained.ordered_gapped_store_steps, "copy witness included tail or disjoint ranges");
  }
  {
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax);
    a.lea(rsi, rsi, 16); a.lea(rdi, rdi, 16); a.dec(rcx); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = p.regs[rdi] = kLarge; p.regs[rcx] = 9;
    const auto result = check_memory(p, "overlapping copy with holes");
    require(result.gained.ordered_gapped_store_steps == 7 * p.count &&
            result.gained.ordered_overlap_copy_steps == 7 * p.count &&
            result.gained.ordered_layout_witnessed_steps == 7 * p.count, "double-counted overlapping layout tags");
    const auto declined = run(*pair, p, kCode + 128, 2, "declined overlapping copy with holes");
    require(!declined.gained.ordered_layout_witnessed_steps && !declined.gained.ordered_overlap_copy_steps &&
            !declined.gained.ordered_gapped_store_steps, "declined layout credited uncommitted steps");
  }
  std::cout << "MEMORY_LAW_ORDERED_PASS counted_lists=1 data_exits=2 read_operate_write=1 alias_cases=8 sparse_cases=2 register_exits=5\n";
}

// Repeat the identical request before executing anything. Opportunities can overlap;
// only subsequent committed loop instructions belong to the observed retirement count.
void short_loop_retirements() {
  Cpu::ShortLoopRejections future_threshold;
  future_threshold.record(65, 100, 3);
  future_threshold.record(0, 99, 3);
  require(future_threshold.other_attempts == 2, "unsupported thresholds must remain unclassified");
  constexpr unsigned memory = 1;
  constexpr unsigned few = std::size_t(lp::Plan::Decline::FewRounds);
  for (unsigned test = 0; test < 4; ++test) {
    Guest guest(true);
    auto& cpu = guest.cpu;
    Asm a;
    if (test == 2) {  // ordered search: the word at +16 is the third probe
      a.cmp_memory(rax, rsi, 0); a.lea(rsi, rsi, 8); a.jcc_back(5);
      cpu.regs[rax] = 13;
      cpu.write64(kLarge, 0);
      cpu.write64(kLarge + 8, 0);
      cpu.write64(kLarge + 16, 13);
    } else {
      a.load(8, rax, rsi, Asm::none, 0, 0); a.ri(0, rsi, 8); a.dec(rcx); a.jcc_back(5);
    }
    const auto program = finish(a);
    const unsigned remaining = test == 2 ? 2 : test == 3 ? 7 : 3;
    cpu.memory.write_block(kCode, program.code.data(), program.code.size());
    cpu.regs[rsi] = kLarge;
    cpu.regs[rcx] = remaining + 1;
    cpu.eip = kCode;
    for (unsigned i = 0; i < a.count; ++i) require(cpu.step() == StepResult::Executed, "backedge fixture");
    require(cpu.eip == kCode && cpu.memory_law_candidate(), "short-loop site not admitted");
    const unsigned grant = test == 1 ? 2 : test == 3 ? a.count * 2 : 1024;
    const auto before = cpu.evolution_stats();
    for (unsigned attempt = 0; attempt < 2; ++attempt)
      require(!cpu.try_memory_law_batch(grant), "short candidate unexpectedly committed");
    const auto& stats = cpu.evolution_stats();
    const auto& observed = stats.short_loops[memory];
    const auto& prior = before.short_loops[memory];
    require(stats.memory_declined[few] == before.memory_declined[few] + 2 &&
            stats.few_rounds_retired[memory] == before.few_rounds_retired[memory], "dry probes retired work");
    if (test == 0 || test == 2) {
      require(observed.guest_exit_rounds[remaining] == prior.guest_exit_rounds[remaining] + 2 &&
              observed.guest_exit_candidate_steps == prior.guest_exit_candidate_steps + 2 * remaining * a.count,
              "known guest exit mismeasured");
    } else {
      require(observed.budget_rounds[grant / a.count] == prior.budget_rounds[grant / a.count] + 2 &&
              observed.budget_candidate_steps == prior.budget_candidate_steps + 2 * (grant / a.count) * a.count &&
              observed.guest_exit_candidate_steps == prior.guest_exit_candidate_steps,
              "insufficient scheduler budget claimed a guest exit");
    }
    for (unsigned i = 0; i < remaining * a.count; ++i)
      require(cpu.step() == StepResult::Executed, "short fallback did not retire");
    require(cpu.step() == StepResult::Halted, "short fallback overran exit");
    require(stats.few_rounds_exits[memory] == before.few_rounds_exits[memory] + 1 &&
            stats.few_rounds_interrupted[memory] == before.few_rounds_interrupted[memory] &&
            !stats.few_rounds_pending[memory], "closed loop reported as interrupted or pending");
    require(stats.few_rounds_retired[memory] - before.few_rounds_retired[memory] == remaining * a.count,
            "overlapping rejections, HLT, or the first backedge credited as new loop work");
  }
  // The native composer uses 32 rounds and runs in a speculative frame. A
  // larger register-only bin must be published exactly when the block commits.
  for (bool translated : {false, true}) {
#if !defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (translated) continue;
#endif
    Guest guest(true);
    auto& cpu = guest.cpu;
    cpu.enable_ether_arm64_blocks(translated);
    cpu.set_composer_first(true);
    Asm a;
    a.ri(0, rax, 1); a.ri(0, rcx, 1); a.rr(0x39, rcx, rdx); a.jcc_back(2);
    const unsigned remaining = translated ? 19 : 3;
    const auto program = finish(a);
    cpu.memory.write_block(kCode, program.code.data(), program.code.size());
    cpu.eip = kCode;
    cpu.regs[rax] = cpu.regs[rcx] = 0;
    cpu.regs[rdx] = remaining + 1;
    for (unsigned i = 0; i < a.count; ++i) require(cpu.step() == StepResult::Executed, "register backedge");
    const auto before = cpu.evolution_stats();
    const auto retired = translated ? cpu.try_ether_arm64_block(1024) : cpu.try_state_vector_batch(1024);
    const auto& after = cpu.evolution_stats();
    require(retired == remaining * a.count && cpu.eip == kCode + a.out.size(), "register fallback lost retirements");
    require(after.short_loops[0].guest_exit_rounds[remaining] == before.short_loops[0].guest_exit_rounds[remaining] + 1 &&
            after.composer_declined[few] == before.composer_declined[few] + 1 &&
            after.few_rounds_retired[0] == before.few_rounds_retired[0] + retired,
            "register fallback or its guest horizon was counted incorrectly");
  }
  std::cout << "SHORT_LOOP_ACCOUNT_PASS analytic_and_ordered=2 grant_bins=0,2 retry=2 register_fallback=1\n";
}

// What must stop a region, each against single steps.
void interventions() {
  auto pair = std::make_unique<Pair>();
  Random random{0x77};
  const auto fresh = [&] {
    renew(pair);
    pair->scramble(random, kPool, kPoolPages);
    pair->scramble(random, kLarge, 512);
  };
  fresh();
  constexpr std::uint64_t rounds = 6000;
  const auto fill = [&](std::uint64_t at, std::uint64_t value, std::uint64_t count) {
    Asm a; a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(0, rdi, 8); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = at; p.regs[rax] = value; p.regs[rcx] = count;
    return p;
  };
  const auto copy = [&](std::uint64_t from, std::uint64_t to, std::uint64_t count) {
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(0, rsi, 8); a.ri(0, rdi, 8);
    a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = from; p.regs[rdi] = to; p.regs[rcx] = count;
    return p;
  };
  unsigned slot = 0;
  const auto code = [&] { return kCode + 64 * (slot++ % 48); };

  // A page that is not there: the fault is the instruction's, at the same store, with the same memory behind it.
  pair->entry(5, 0);
  auto result = run(*pair, fill(kSmall + 8, 0x1111, rounds), code(), 1U << 30, "a page not present ahead of a fill");
  require(result.outcome.faulted && result.gained.memory_batches >= 1, "the fill did not stop at the missing page as a law");
  fresh();
  pair->entry(3, 0);
  result = run(*pair, copy(kSmall + 16, kLarge + 64, rounds), code(), 1U << 30, "a page not present ahead of the source of a copy");
  require(result.outcome.faulted && result.gained.memory_batches >= 1, "the copy did not stop at the missing page as a law");
  fresh();

  // The same going down: the page below is missing. The store comes first in the round, so the
  // flags at the fault are the ones the round before left.
  {
    Asm a; a.store(8, rdi, Asm::none, 0, -8, rax); a.ri(5, rdi, 8); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kSmall + 30 * kPage + 16; p.regs[rax] = 0x1212; p.regs[rcx] = rounds;
    pair->entry(24, 0);
    result = run(*pair, p, code(), 1U << 30, "a page not present below a fill that goes down");
    require(result.outcome.faulted && result.gained.memory_batches >= 1, "the fill going down did not stop at the missing page as a law");
    fresh();
  }
  // Two reads stored crosswise: each element comes out with its halves swapped. Not a copy.
  {
    Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.load(8, rbx, rsi, Asm::none, 0, 8); a.store(8, rdi, Asm::none, 0, 0, rbx);
    a.store(8, rdi, Asm::none, 0, 8, rax); a.ri(0, rsi, 16); a.ri(0, rdi, 16); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rsi] = kSmall + 64; p.regs[rdi] = kLarge + 64; p.regs[rcx] = 3000;
    result = run(*pair, p, code(), 1U << 30, "two reads stored crosswise");
    require(result.outcome.halted && result.gained.memory_copy_bytes == 0, "a swap was taken for a copy");
  }
  // Accessed and dirty bits still clear: the instruction sets them; the tables end the same.
  for (unsigned i = 2; i < 40; i += 3) pair->entry(i, (kPool + i * kPage) | 0x03 | (i % 2 ? 0x20 : 0));
  result = run(*pair, fill(kSmall + 8, 0x2222, rounds), code(), 1U << 30, "entries with accessed or dirty still clear");
  require(result.outcome.halted && result.gained.memory_batches >= 3 && result.gained.memory_fill_bytes > (rounds - 60) * 8,
          "the fill did not go on by regions between the entries");

  {
    Asm a; a.ri(5, rdi, 8); a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rdi] = kSmall + 60 * kPage + 16; p.regs[rax] = 0x2323; p.regs[rcx] = rounds;
    for (unsigned i = 50; i < 60; i += 3) pair->entry(i, (kPool + i * kPage) | 0x03 | (i % 2 ? 0x20 : 0));
    result = run(*pair, p, code(), 1U << 30, "going down over entries with accessed or dirty still clear");
    require(result.outcome.halted && result.gained.memory_batches >= 3 && result.gained.memory_fill_bytes > (rounds - 60) * 8,
            "the fill going down did not go on by regions between the entries");
  }
  // The same frame under two addresses, as source and as destination.
  result = run(*pair, copy(kSmall + 4096, kPool + 4096 + 800, 400), code(), 1U << 30, "one frame under two addresses");
  require(result.outcome.halted && result.gained.memory_copy_bytes == 0, "a copy onto its own source through another address was made a region");
  // Source over destination, both ways.
  result = run(*pair, copy(kLarge + 64, kLarge + 64 + 24, rounds), code(), 1U << 30, "a copy that runs into what it wrote");
  require(result.outcome.halted && result.gained.memory_copy_bytes == 0, "an overlapping copy was made a region");
  result = run(*pair, copy(kLarge + 4096 + 40, kLarge + 4096, rounds), code(), 1U << 30, "a copy toward lower addresses over itself");
  require(result.outcome.halted && result.gained.memory_copy_bytes == 0, "an overlapping copy was made a region");
  // A read that stays put, in the path of the stores.
  {
    Asm a; a.add_memory(rax, r8, 0); a.store(8, rdi, Asm::none, 0, 0, rbx); a.ri(0, rdi, 8); a.ri(5, rcx, 1); a.jcc_back(5);
    auto p = finish(a); p.regs[rbx] = 9; p.regs[rcx] = 600; p.regs[r8] = kLarge + 8192 + 800; p.regs[rdi] = kLarge + 8192;
    result = run(*pair, p, code(), 1U << 30, "a value read every round from where the stores arrive");
    // Until the stores have passed the value, every round runs as written; what is left after it is a region.
    require(result.outcome.halted && result.gained.memory_fill_bytes <= (600 - 101) * 8,
            "a fill over a value the loop reads was made a region");
  }
  // The loop's own bytes: a copy that rewrites its page with the same bytes it already holds.
  {
    const auto at = kCode + 0x400;
    const auto program = copy(kLarge + kMiB, kCode, 512);
    std::array<std::uint8_t, kPage> page;
    pair->slow.cpu.memory.read_block(kCode, page.data(), kPage);
    std::copy(program.code.begin(), program.code.end(), page.begin() + 0x400);
    pair->write(kLarge + kMiB, page.data(), kPage);
    result = run(*pair, program, at, 1U << 30, "a copy over the page that holds the loop");
    require(result.outcome.halted, "the loop over its own page did not finish");
  }
  // The loop's own bytes, with other bytes: stores that walk into the loop and turn it into HLT.
  // From the round that reaches it, what runs is what was stored.
  {
    const auto at = kCode + 0x800;
    auto program = fill(at - 4096 + 24, 0xf4f4f4f4f4f4f4f4ULL, 2000);
    result = run(*pair, program, at, 1U << 30, "a fill that walks into the loop and rewrites it");
    require(result.outcome.halted && result.outcome.steps < 2000 * 4 && result.gained.memory_batches >= 1,
            "the fill over the loop itself did not stop where the stored bytes say");
  }
  // A page that may not be written while write protection is on.
  pair->both([](Guest& guest) { guest.cpu.cr0 |= 0x10000U; });
  pair->entry(7, (kPool + 7 * kPage) | 0x61);
  result = run(*pair, fill(kSmall + 8, 0x4444, rounds), code(), 1U << 30, "a read-only page ahead of a fill");
  require(result.outcome.faulted && result.gained.memory_batches >= 1, "the fill did not stop at the read-only page as a law");
  fresh();
  // Grants that cut the loop anywhere.
  for (unsigned budget : {1U, 3U, 4U, 15U, 16U, 17U, 63U, 400U, 4097U, 20'001U}) {
    result = run(*pair, fill(kSmall + 16, budget, rounds), code(), budget, "a grant of " + std::to_string(budget));
    require(result.outcome.halted && result.largest <= budget, "a grant was exceeded");
  }
  // Other bytes at the same address: the law is the law of the bytes that are there now.
  const auto shared = code();
  result = run(*pair, fill(kLarge + 64, 0x3333, rounds), shared, 1U << 30, "first loop at an address");
  result = run(*pair, copy(kSmall + 64, kLarge + 64, rounds), shared, 1U << 30, "another loop at the same address");
  require(result.gained.memory_copy_bytes == (rounds - 2) * 8, "the law of the old bytes answered for the new ones");
  // Memory changed from outside between two answers: each answer reads the universe as it is then.
  {
    const std::uint64_t value = 0xfeedfacecafef00dULL;
    pair->write(kSmall + 4096 * 9, reinterpret_cast<const std::uint8_t*>(&value), 8);
    result = run(*pair, copy(kSmall + 64, kLarge + 64, rounds), shared, 1U << 30, "the source changed between two runs");
    require(result.outcome.halted && result.gained.memory_copy_bytes == (rounds - 2) * 8, "the copy after an outside write was not resolved");
  }
  std::cout << "MEMORY_LAW_INTERVENTIONS missing page, read-only page, clear bits, one frame twice, overlap, the "
               "loop's own bytes kept and rewritten, grants, changed code and outside writes: all equal to single steps\n";
}

// Loops put together at random from loads, stores, pointer steps and exits.
struct Tally { std::uint64_t cases = 0, resolved = 0, steps = 0, by_law = 0, faults = 0, fill = 0, copy = 0; };
Tally random_loops(std::uint64_t seed, unsigned cases, bool dispatch) {
  auto pair = std::make_unique<Pair>();
  Random random{seed};
  const auto fresh = [&] {
    renew(pair);
    pair->scramble(random, kPool, kPoolPages);
    pair->scramble(random, kLarge, 512);
  };
  fresh();
  if (dispatch) pair->fast.cpu.set_memory_law_examine_pace(4096);
  constexpr unsigned pool_regs[]{rax, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15};
  Tally tally;
  for (unsigned i = 0; i < cases; ++i) {
    // The table: mostly whole, sometimes with frames out of order, missing, or with bits clear.
    if (random.chance(35)) {
      for (unsigned k = 0; k < 6; ++k) {
        const auto entry = unsigned(random.below(512));
        const auto frame = random.chance(60) ? entry : unsigned(random.below(kPoolPages));
        const auto bits = random.chance(15) ? 0U : random.chance(25) ? (random.chance(50) ? 0x03U : 0x23U) : 0x63U;
        pair->entry(entry, bits ? (kPool + std::uint64_t(frame) * kPage) | bits : 0);
      }
    }
    if (random.chance(20)) pair->scramble(random, kPool + random.below(kPoolPages - 8) * kPage, 8);

    std::array<unsigned, 14> order;
    for (unsigned k = 0; k < order.size(); ++k) order[k] = pool_regs[k];
    for (unsigned k = unsigned(order.size()); k > 1; --k) std::swap(order[k - 1], order[random.below(k)]);
    unsigned next = 0;
    const auto take = [&] { return order[next++]; };
    const unsigned counter = rcx, bound = take();
    const std::uint64_t rounds = 1 + random.below(random.chance(60) ? 400 : 6000);

    Program program;
    Asm a;
    struct Stream { unsigned base, width; int disp; bool indexed; std::int64_t step; };
    std::vector<Stream> streams;
    std::vector<unsigned> temporaries;
    const unsigned loads = unsigned(random.below(3)), stores = unsigned(random.below(4));
    const std::int64_t counter_step = 1 + std::int64_t(random.below(3));
    const unsigned exit = unsigned(random.below(4));  // 0 dec/jnz, 1 sub/jnz, 2 add+cmp/jb, 3 add+cmp/jne
    const bool counts_up = exit >= 2;
    struct Item { int kind; unsigned a, b; };  // 0 load stream a into b; 1 store b into stream a; 2 step stream a
    std::vector<Item> items;
    const auto new_stream = [&](unsigned width) {
      Stream stream;
      stream.width = width;
      stream.disp = random.chance(50) ? 0 : int(random.below(40)) - 16;
      stream.indexed = counts_up && random.chance(25);
      if (!streams.empty() && random.chance(25) && !streams.back().indexed && !stream.indexed) {
        // Beside the last stream, on the same pointer: a candidate to tile with it.
        stream.base = streams.back().base;
        stream.disp = streams.back().disp + int(streams.back().width);
        stream.step = 0;
      } else {
        stream.base = take();
        const std::int64_t factor = random.chance(80) ? 1 : 1 + std::int64_t(random.below(3));
        stream.step = stream.indexed ? 0 : (random.chance(80) ? 1 : -1) * std::int64_t(width) * factor;
        if (random.chance(10)) stream.step = 0;
        if (stream.step) items.push_back({2, unsigned(streams.size()), 0});
      }
      streams.push_back(stream);
      return unsigned(streams.size() - 1);
    };
    constexpr unsigned widths[]{1, 4, 8, 8, 8, 4};
    for (unsigned k = 0; k < loads && next + 2 < order.size(); ++k) {
      const auto temporary = take();
      temporaries.push_back(temporary);
      const auto width = widths[random.below(6)];
      items.push_back({0, new_stream(width), temporary});
    }
    const unsigned fixed_value = take();
    for (unsigned k = 0; k < stores && next + 1 < order.size(); ++k) {
      unsigned value = fixed_value, width = widths[random.below(6)];
      if (!temporaries.empty() && random.chance(45)) {
        const auto which = unsigned(random.below(temporaries.size()));
        value = temporaries[which];
        if (random.chance(85)) width = streams[which].width;  // loads were the first streams made
      } else if (random.chance(8)) {
        value = counter;
      }
      items.push_back({1, new_stream(width), value});
    }
    // Any order: a store may come before the load that feeds it, a step before its access.
    if (random.chance(60)) {
      std::stable_sort(items.begin(), items.end(), [](const Item& x, const Item& y) { return x.kind < y.kind; });
    } else {
      for (std::size_t k = items.size(); k > 1; --k) std::swap(items[k - 1], items[random.below(k)]);
    }
    // Where each stream starts: so that the pointers stay inside mapped memory, most of the time.
    for (auto& value : program.regs) value = random.chance(30) ? random.below(64) : random.next();
    const std::uint64_t first_count = counts_up ? random.below(50) * counter_step : rounds * counter_step;
    for (auto& stream : streams) {
      const auto scale = stream.indexed ? stream.width : 0;
      const std::uint64_t reach = stream.indexed ? (rounds + 60) * counter_step * scale + 64
                                                 : rounds * std::uint64_t(stream.step < 0 ? -stream.step : stream.step) + 64;
      std::uint64_t area, size;
      switch (random.below(8)) {
        case 0: case 1: case 2: area = kLarge; size = 2 * kMiB; break;
        case 3: area = kPool; size = kPoolPages * kPage; break;
        default: area = kSmall; size = 2 * kMiB;
      }
      std::uint64_t room = size > reach + 128 ? size - reach - 128 : 0;
      auto low = area + 64 + (room ? random.below(room) : 0);
      if (random.chance(4)) low = area + size - 512;  // runs off the end of its area
      // A base register may already have a start from an earlier stream on it.
      bool placed = false;
      for (const auto& other : streams)
        if (&other != &stream && other.base == stream.base && &other < &stream) placed = true;
      if (!placed) program.regs[stream.base] = stream.step < 0 ? low + reach : low;
      if (stream.indexed) program.regs[stream.base] = low;
    }
    // Now and then two streams on top of each other, or one address apart.
    if (streams.size() >= 2 && random.chance(12)) {
      const auto& one = streams[random.below(streams.size())];
      const auto& two = streams[random.below(streams.size())];
      if (one.base != two.base) program.regs[two.base] = program.regs[one.base] + (random.chance(50) ? 0 : random.below(64));
    }
    for (const auto& item : items) {
      const auto& stream = streams[item.a];
      const int index = stream.indexed ? int(counter) : Asm::none;
      const unsigned scale = stream.width == 8 ? 3 : stream.width == 4 ? 2 : 0;
      if (item.kind == 0) a.load(stream.width, item.b, stream.base, index, scale, stream.disp);
      else if (item.kind == 1) a.store(stream.width, stream.base, index, scale, stream.disp, item.b);
      else if (random.chance(15)) a.lea(stream.base, stream.base, int(stream.step));
      else if (stream.step > 0) a.ri(0, stream.base, int(stream.step));
      else a.ri(5, stream.base, int(-stream.step));
    }
    program.regs[counter] = first_count;
    if (exit == 0) { a.dec(counter); a.jcc_back(5); program.regs[counter] = rounds; }
    else if (exit == 1) { a.ri(5, counter, int(counter_step)); a.jcc_back(5); }
    else {
      a.ri(0, counter, int(counter_step)); a.rr(0x39, counter, bound); a.jcc_back(exit == 2 ? 2 : 5);
      program.regs[bound] = first_count + rounds * counter_step;
    }
    program.count = a.count;
    program.code = a.out;
    program.code.push_back(0xf4);

    unsigned budget;
    switch (random.below(4)) {
      case 0: budget = 1 + unsigned(random.below(a.count * 8)); break;
      case 1: budget = a.count * unsigned(4 + random.below(300)) + unsigned(random.below(a.count)); break;
      default: budget = 1U << 20;
    }
    ++tally.cases;
    Result result;
    try {
      result = run(*pair, program, kCode + 64 * (i % 48), budget, "seed " + std::to_string(seed) + " case " + std::to_string(i),
                   400'000, dispatch);
    } catch (const std::exception& error) {
      std::string text;
      static constexpr char digits[] = "0123456789abcdef";
      for (const auto byte : program.code) { text += digits[byte >> 4]; text += digits[byte & 15]; }
      throw std::runtime_error(std::string(error.what()) + " [loop " + text + "]");
    }
    tally.steps += result.outcome.steps;
    tally.by_law += result.gained.memory_steps;
    tally.resolved += result.gained.memory_batches != 0;
    tally.fill += result.gained.memory_fill_bytes;
    tally.copy += result.gained.memory_copy_bytes;
    if (result.outcome.faulted) {
      ++tally.faults;
      fresh();
    }
  }
  std::cout << "MEMORY_LAW_RANDOM " << (dispatch ? "through_the_machine_loop" : "law_asked_directly") << " seed=0x"
            << std::hex << seed << std::dec << " loops=" << tally.cases
            << " resolved_by_law=" << tally.resolved << " instructions=" << tally.steps << " not_executed=" << tally.by_law
            << " filled=" << tally.fill << " copied=" << tally.copy << " ended_in_fault=" << tally.faults << '\n';
  return tally;
}

// What it costs and what it leaves resident, against running the rounds.
void measure() {
  for (const bool copying : {false, true}) {
    std::cout << "MEMORY_LAW_SCALE " << (copying ? "copy" : "fill") << " ns_by_law/ns_by_steps:";
    for (const std::uint64_t bytes : {4096ULL, 65536ULL, 1048576ULL}) {
      Pair pair;
      Asm a;
      if (copying) a.load(8, rax, rsi, Asm::none, 0, 0);
      a.store(8, rdi, Asm::none, 0, 0, rax);
      if (copying) a.ri(0, rsi, 8);
      a.ri(0, rdi, 8); a.ri(5, rcx, 1); a.jcc_back(5);
      auto program = finish(a);
      program.regs[rsi] = kPool; program.regs[rdi] = kLarge; program.regs[rax] = 0; program.regs[rcx] = bytes / 8;
      std::uint64_t ns[2]{};
      unsigned which = 0;
      pair.both([&](Guest& guest) {
        auto& cpu = guest.cpu;
        cpu.memory.write_block(kCode, program.code.data(), program.code.size());
        cpu.regs = program.regs; cpu.regs[Cpu::ESP] = kStack; cpu.eflags = 2; cpu.eip = kCode; cpu.halted = false;
        const auto start = std::chrono::steady_clock::now();
        while (!cpu.halted && !cpu.fault) {
          if (cpu.memory_law_candidate() && cpu.try_memory_law_batch(1U << 30)) continue;
          cpu.step();
        }
        ns[which++] = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
      });
      same_memory(pair, "scale");
      std::cout << ' ' << bytes << ":" << ns[0] << '/' << ns[1];
    }
    std::cout << '\n';
  }
  // A region the memory holds as a rule, copied: the copy should not make its bytes.
  Pair pair;
  constexpr std::uint64_t pages = 256;
  pair.fill(kPool, 0, pages * kPage);
  Asm a; a.load(8, rax, rsi, Asm::none, 0, 0); a.store(8, rdi, Asm::none, 0, 0, rax); a.ri(0, rsi, 8); a.ri(0, rdi, 8);
  a.ri(5, rcx, 1); a.jcc_back(5);
  auto program = finish(a);
  program.regs[rsi] = kPool; program.regs[rdi] = kLarge; program.regs[rcx] = pages * kPage / 8;
  const auto dense_before_fast = pair.fast.cpu.memory.allocated_pages(), dense_before_slow = pair.slow.cpu.memory.allocated_pages();
  const auto result = run(pair, program, kCode, 1U << 30, "a copy of a region under a rule", 4'000'000);
  const auto made_fast = pair.fast.cpu.memory.allocated_pages() - dense_before_fast;
  const auto made_slow = pair.slow.cpu.memory.allocated_pages() - dense_before_slow;
  require(result.gained.memory_copy_bytes >= (pages - 1) * kPage, "the copy of the rule region was not resolved");
  std::cout << "MEMORY_LAW_MATERIALIZED copying " << pages << " pages held as a rule: pages made dense by the law "
            << made_fast << ", by single steps " << made_slow << "; whole pages handed over "
            << result.gained.memory_whole_pages << "; instructions " << result.outcome.steps << ", not executed "
            << result.gained.memory_steps << '\n';
  require(made_fast <= made_slow, "the law made more pages resident than the rounds do");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const unsigned cases = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 0)) : 1500;
    deduced();
    memory_accumulators();
    data_exit_searches();
    folded_word_updates();
    ordered_regions();
    short_loop_retirements();
    interventions();
    Tally total;
    for (const std::uint64_t seed : {0x9ULL, 0xc0ffeeULL, 0x20261209ULL, 0xd15ULL}) {
      const auto tally = random_loops(seed, cases, seed == 0xd15ULL);
      total.cases += tally.cases;
      total.resolved += tally.resolved;
    }
    require(total.resolved * 12 > total.cases, "too few random loops were resolved by their composed law");
    measure();
    std::cout << "MEMORY_LAW_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "MEMORY_LAW_FAIL " << error.what() << '\n';
    return 1;
  }
}
