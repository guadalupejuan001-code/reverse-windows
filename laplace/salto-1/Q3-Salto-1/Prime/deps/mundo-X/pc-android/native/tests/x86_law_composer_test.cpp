// Laplace 11: the composer of laws, against the processor.
//
// Nothing here is recognised by shape. Each instruction Ether decodes states
// its law; the law of a block is their composition; a loop is resolved when
// the composed law says how its places evolve. So the tests build programs
// the engine has never seen and require the same registers, RIP and retired
// instructions as running them one instruction at a time.
#include "../pc_machine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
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

constexpr std::uint64_t pool = 0x40000, slot_bytes = 64, slots = 2048, fixed_code = 0xa000, stack = 0x19000;
std::uint64_t checks = 0;
void require(bool value, const std::string& message) {
  ++checks;
  if (!value) throw std::runtime_error(message);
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

// A small assembler for the register forms Ether decodes.
struct Asm {
  Bytes out;
  unsigned count = 0;
  void rex(bool wide, unsigned reg, unsigned rm, bool always = false) {
    const auto prefix = std::uint8_t(0x40 | (wide ? 8 : 0) | (reg >= 8 ? 4 : 0) | (rm >= 8 ? 1 : 0));
    if (prefix != 0x40 || always) out.push_back(prefix);
  }
  void modrm(unsigned reg, unsigned rm) { out.push_back(std::uint8_t(0xc0 | ((reg & 7) << 3) | (rm & 7))); }
  void imm(std::uint64_t value, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) out.push_back(std::uint8_t(value >> (8 * i))); }
  // opcode r/m,reg  (01 add, 29 sub, 21 and, 09 or, 31 xor, 39 cmp, 85 test, 89 mov)
  void rr(unsigned opcode, unsigned destination, unsigned source, bool wide) {
    rex(wide, source, destination); out.push_back(std::uint8_t(opcode)); modrm(source, destination); ++count;
  }
  // 83 /group ib  (0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp)
  void ri(unsigned group, unsigned destination, std::int8_t value, bool wide) {
    rex(wide, 0, destination); out.push_back(0x83); modrm(group, destination); imm(std::uint8_t(value), 1); ++count;
  }
  void inc_dec(unsigned reg, bool wide, bool down) { rex(wide, 0, reg); out.push_back(0xff); modrm(down, reg); ++count; }
  // c1 /group ib  (0 rol, 1 ror, 4 shl, 5 shr, 7 sar)
  void shift(unsigned group, unsigned reg, unsigned amount, bool wide) {
    rex(wide, 0, reg); out.push_back(0xc1); modrm(group, reg); imm(amount, 1); ++count;
  }
  // lea destination,[base + index*2^scale + displacement8]
  void lea(unsigned destination, unsigned base, unsigned index, unsigned scale, std::int8_t displacement, bool wide) {
    out.push_back(std::uint8_t(0x40 | (wide ? 8 : 0) | (destination >= 8 ? 4 : 0) | (index >= 8 ? 2 : 0) | (base >= 8 ? 1 : 0)));
    out.push_back(0x8d);
    out.push_back(std::uint8_t(0x44 | ((destination & 7) << 3)));
    out.push_back(std::uint8_t((scale << 6) | ((index & 7) << 3) | (base & 7)));
    imm(std::uint8_t(displacement), 1);
    ++count;
  }
  void movzx(unsigned destination, unsigned source, bool from_word) {
    rex(false, destination, source, true); out.push_back(0x0f); out.push_back(from_word ? 0xb7 : 0xb6); modrm(destination, source); ++count;
  }
  void movsxd(unsigned destination, unsigned source) { rex(true, destination, source); out.push_back(0x63); modrm(destination, source); ++count; }
  void nop() { out.push_back(0x90); ++count; }
  void jcc_back(unsigned condition) {
    out.push_back(std::uint8_t(0x70 | condition));
    out.push_back(std::uint8_t(0 - (out.size() + 1)));
    ++count;
  }
};

void boot(PcMachine& machine, bool translated) {
  machine.boot_long_mode_demo();
  machine.run(4000);
  auto& cpu = machine.cpu;
  require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
  cpu.halted = false;
  cpu.regs[Cpu::ESP] = stack;
  cpu.enable_page_translation_cache();
  cpu.set_law_composer(true);  // off in a bare processor, which behaves as Laplace 10
  cpu.enable_ether_arm64_blocks(translated);
  machine.enable_boot_acceleration();
}
struct State {
  std::array<std::uint64_t, 16> regs;
  std::uint64_t rip, steps;
  std::uint32_t flags;
  bool operator==(const State& o) const { return regs == o.regs && rip == o.rip && steps == o.steps && flags == o.flags; }
};
State capture(const Cpu& cpu) { return {cpu.regs, cpu.eip, cpu.instructions, cpu.eflags}; }
std::string describe(const Bytes& bytes, const State& a, const State& b) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string text = " code=";
  for (const auto byte : bytes) { text += digits[byte >> 4]; text += digits[byte & 15]; }
  text += " rip=" + std::to_string(a.rip) + "/" + std::to_string(b.rip) + " steps=" + std::to_string(a.steps) + "/" +
      std::to_string(b.steps) + " flags=" + std::to_string(a.flags) + "/" + std::to_string(b.flags);
  for (unsigned i = 0; i < 16; ++i)
    if (a.regs[i] != b.regs[i]) text += " r" + std::to_string(i) + "=" + std::to_string(a.regs[i]) + "/" + std::to_string(b.regs[i]);
  return text;
}

constexpr unsigned usable[]{0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
unsigned pick(Random& random) { return usable[random.below(std::size(usable))]; }

// One random operation on registers, from everything the binding states a law for.
// Ether takes a shift only before anything else in the block has set flags.
void random_operation(Asm& a, Random& random, unsigned destination, unsigned source, bool& flagged) {
  const bool wide = random.chance(65);
  auto kind = random.below(14);
  if (kind == 8 && flagged) kind = 9;
  if (kind == 9 || kind == 10 || kind == 11 || kind == 12 || kind == 5) {} else flagged = true;
  switch (kind) {
    case 0: a.rr(0x01, destination, source, wide); break;
    case 1: a.rr(0x29, destination, source, wide); break;
    case 2: a.rr(0x31, destination, source, wide); break;
    case 3: a.rr(0x21, destination, source, wide); break;
    case 4: a.rr(0x09, destination, source, wide); break;
    case 5: a.rr(0x89, destination, source, wide); break;
    case 6: a.ri(unsigned(std::array<unsigned, 5>{0, 1, 4, 5, 6}[random.below(5)]), destination, std::int8_t(random.next()), wide); break;
    case 7: a.inc_dec(destination, wide, random.chance(50)); break;
    case 8: a.shift(unsigned(std::array<unsigned, 3>{4, 5, 7}[random.below(3)]), destination, unsigned(random.below(wide ? 64 : 32)), wide); break;
    case 13: a.shift(unsigned(random.below(2)), destination, unsigned(random.below(wide ? 64 : 32)), wide); break;
    case 9: a.lea(destination, source, usable[random.below(7)], unsigned(random.below(4)), std::int8_t(random.next()), wide); break;
    case 10: a.movzx(destination, source, random.chance(50)); break;
    case 11: a.movsxd(destination, source); break;
    case 12: a.nop(); break;
    default: break;
  }
}

// The law of a block, evaluated, is what the processor does with the block.
// This is the exactness of every elementary law and of their composition.
void composed_law_is_the_block(std::uint64_t seed, unsigned cases) {
  PcMachine machine;
  boot(machine, false);
  auto& cpu = machine.cpu;
  Random random{seed};
  std::uint64_t laws_checked = 0, nodes = 0;
  for (unsigned i = 0; i < cases; ++i) {
    Asm a;
    const unsigned operations = 1 + unsigned(random.below(9));
    bool flagged = false;
    for (unsigned k = 0; k < operations; ++k) random_operation(a, random, pick(random), pick(random), flagged);
    // End in a compare or a test and a branch of any of the conditions stated over operands.
    const unsigned left = pick(random), right = pick(random);
    const bool wide = random.chance(60);
    switch (random.below(4)) {
      case 0: a.rr(0x39, left, right, wide); break;
      case 1: a.rr(0x85, left, right, wide); break;
      case 2: a.ri(7, left, std::int8_t(random.next()), wide); break;
      default: a.inc_dec(left, wide, true); break;
    }
    static constexpr unsigned conditions[]{2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15};
    const unsigned code = conditions[random.below(std::size(conditions))];
    a.jcc_back(code);
    const auto address = pool + (i % slots) * slot_bytes;
    const auto block = arm64::decode(a.out.data(), unsigned(a.out.size()), address);
    if (block.size != a.out.size() || block.count != a.count) continue;  // an order of flags Ether leaves to the interpreter
    const auto law = laws::block_law(block);
    if (!law.complete) continue;  // past the budget: a barrier, resolved canonically
    require(law.taken != lp::kNone && law.steps == block.count, "a block law lost its branch or its work");

    std::array<std::uint64_t, 16> before;
    for (auto& value : before) value = random.chance(30) ? random.below(64) : random.next();
    before[Cpu::ESP] = stack;
    cpu.memory.write_block(address, a.out.data(), a.out.size());
    cpu.regs = before;
    cpu.eflags = 2;
    cpu.eip = address;
    for (unsigned k = 0; k < block.count; ++k) require(cpu.step() == StepResult::Executed, "a generated block faulted");

    std::vector<std::uint64_t> value(law.graph.size());
    std::vector<char> good(law.graph.size());
    static_assert(sizeof(bool) == sizeof(char));
    law.graph.evaluate(
        [&](lp::Place place, std::uint64_t& out) {
          if (place.space != lp::Space::Register) return false;
          out = before[place.index];
          return true;
        },
        [](std::uint64_t, unsigned, std::uint32_t, std::uint64_t&) { return false; }, value.data(),
        reinterpret_cast<bool*>(good.data()));
    auto expected = before;
    for (const auto& item : law.assigns) {
      if (item.place.space != lp::Space::Register) continue;
      require(good[item.value], "a register's law could not be evaluated");
      expected[item.place.index] = value[item.value];
    }
    bool same = expected == cpu.regs;
    // A condition kept opaque is not judged here; one stated over operands must agree with the processor.
    const bool stated = good[law.taken];
    if (stated) same = same && (value[law.taken] != 0) == (cpu.eip == address);
    if (!same) {
      State s{expected, stated && value[law.taken] ? address : address + a.out.size(), 0, 0};
      require(false, "seed " + std::to_string(seed) + " case " + std::to_string(i) +
                         ": the composed law and the processor disagree:" + describe(a.out, s, capture(cpu)));
    }
    ++laws_checked;
    nodes += law.graph.size();
  }
  require(laws_checked * 3 > cases, "too few generated blocks were decoded whole for this to test their laws");
  std::cout << "COMPOSER_LAW_IS_BLOCK seed=0x" << std::hex << seed << std::dec << " blocks=" << cases
            << " laws_checked=" << laws_checked << " mean_nodes=" << (laws_checked ? nodes / laws_checked : 0) << '\n';
}

struct Loop {
  Bytes bytes;
  unsigned count = 0;
};
struct Run {
  State state;
  unsigned retired = 0;
  Cpu::EvolutionStats stats;
};
// Enter the loop with one real round, then ask for a batch; the reference single-steps the same count.
bool run_loop(PcMachine& fast, PcMachine& scalar, const Loop& loop, const std::array<std::uint64_t, 16>& regs,
              unsigned budget, std::uint64_t address, Run& out, bool translated) {
  for (auto* machine : {&fast, &scalar}) {
    auto& cpu = machine->cpu;
    cpu.memory.write_block(address, loop.bytes.data(), loop.bytes.size());
    cpu.regs = regs;
    cpu.eflags = 2 | Cpu::IF;
    cpu.eip = address;
    cpu.halted = false;
  }
  if (!translated) {
    for (unsigned i = 0; i < loop.count; ++i)
      require(fast.cpu.step() == StepResult::Executed && scalar.cpu.step() == StepResult::Executed, "first round faulted");
    if (fast.cpu.eip != address) return false;
  }
  const auto before = capture(fast.cpu);
  out.retired = translated ? fast.cpu.try_ether_arm64_block(budget) : fast.cpu.try_state_vector_batch(budget);
  require(out.retired <= budget, "a batch retired more than its grant");
  if (!out.retired) {
    require(capture(fast.cpu) == before, "a declined batch changed the processor");
    return false;
  }
  for (unsigned i = 0; i < out.retired; ++i) require(scalar.cpu.step() == StepResult::Executed, "the reference faulted");
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  fast.cpu.materialize_ether_flags();
#endif
  out.state = capture(fast.cpu);
  const auto reference = capture(scalar.cpu);
  require(out.state == reference, "differs from single steps:" + describe(loop.bytes, out.state, reference));
  out.stats = fast.cpu.evolution_stats();
  return true;
}

// Laws nobody wrote: the composer must find them from ADD, LEA, shifts and XOR alone.
void deduced_laws() {
  enum { rax = 0, rcx = 1, rdx = 2, rbx = 3, rsi = 6, rdi = 7, r8 = 8, r9 = 9, r10 = 10, r11 = 11 };
  struct Case { const char* name; Loop loop; std::array<std::uint64_t, 16> regs; unsigned affine, bits; };
  std::vector<Case> cases;
  const auto add = [&](const char* name, Asm a, std::initializer_list<std::pair<unsigned, std::uint64_t>> values) {
    Case item{name, {a.out, a.count}, {}, 0, 0};
    for (unsigned i = 0; i < 16; ++i) item.regs[i] = 0x1111111111111111ULL * i + 7;
    item.regs[Cpu::ESP] = stack;
    for (const auto& [reg, value] : values) item.regs[reg] = value;
    cases.push_back(std::move(item));
  };
  constexpr std::uint64_t rounds = 1000000;
  { Asm a; a.rr(0x01, rax, rbx, true); a.ri(0, rbx, 1, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("A=A+B; B=B+1 (the mandated example)", a, {{rcx, rounds}, {rax, 5}, {rbx, 9}}); }
  { Asm a; a.inc_dec(r9, true, false); a.rr(0x01, r10, r9, true); a.inc_dec(rsi, true, true); a.jcc_back(5);
    add("the same law, other registers, B first", a, {{rsi, rounds}, {r10, 77}, {r9, ~0ULL - 5}}); }
  { Asm a; a.rr(0x01, rax, rbx, false); a.ri(0, rbx, 7, false); a.ri(5, rcx, 3, false); a.jcc_back(5);
    add("the same law at 32 bits, B=B+7, counter by 3", a, {{rcx, 3 * rounds}, {rax, 0xfffffff0}, {rbx, 0x80000000}}); }
  { Asm a; a.rr(0x01, rax, rbx, true); a.rr(0x01, rbx, rdx, true); a.ri(0, rdx, 3, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("A+=B; B+=C; C+=3 (a cubic)", a, {{rcx, rounds}}); }
  { Asm a; a.rr(0x01, rax, rax, true); a.rr(0x01, rax, rbx, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("A=2A+B (a doubling)", a, {{rcx, rounds}, {rax, 3}, {rbx, 0x123456789ULL}}); }
  { Asm a; a.lea(rax, rax, rax, 2, 11, true); a.rr(0x29, rax, rsi, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("A=5A+11-S through LEA", a, {{rcx, rounds}, {rsi, 0x9999}}); }
  { Asm a; a.rr(0x01, rax, rbx, true); a.rr(0x01, rbx, rax, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("A+=B; B+=A (Fibonacci pairs)", a, {{rcx, rounds}, {rax, 0}, {rbx, 1}}); }
  { Asm a; a.shift(4, rax, 3, true); a.rr(0x01, rax, rdi, true); a.rr(0x89, rbx, rax, true); a.ri(0, rdx, 2, true);
    a.rr(0x39, rdx, r8, true); a.jcc_back(2);
    add("A=8A+D with a copy, counting up to a bound", a, {{rdx, 10}, {r8, 10 + 2 * rounds}, {rdi, 0x55}}); }
  { Asm a; a.rr(0x89, rdx, rax, true); a.shift(4, rdx, 13, true); a.shift(0, rax, 7, true); a.rr(0x31, rax, rdx, true);
    a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("X = rol(X,7) xor (X shl 13) (a binary law)", a, {{rcx, rounds}, {rax, 0x9e3779b97f4a7c15ULL}}); }
  { Asm a; a.shift(0, rax, 5, true); a.rr(0x31, rax, rbx, true); a.shift(1, rbx, 3, false); a.ri(6, rbx, 0x5a, false);
    a.ri(0, rsi, 1, true); a.inc_dec(rcx, true, true); a.jcc_back(5);
    add("rotations, XOR and a mask in two registers, with a counter beside them", a, {{rcx, rounds}}); }

  for (bool translated : {false, true}) {
#if !defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (translated) continue;
#endif
    for (const auto& item : cases) {
      PcMachine fast, scalar;
      boot(fast, translated);
      boot(scalar, false);
      // The composer alone, ahead of the older laws: it must find each of these by itself.
      fast.cpu.set_composer_first(true);
      Run run;
      const auto started = std::chrono::steady_clock::now();
      const bool entered = run_loop(fast, scalar, item.loop, item.regs, 1U << 30, fixed_code, run, translated);
      require(entered, std::string("the loop was not answered at all: ") + item.name);
      require(run.stats.composed_batches >= 1 && run.stats.composed_steps + 4 * item.loop.count >= run.retired,
              std::string("the composer did not resolve: ") + item.name + " (composed " +
                  std::to_string(run.stats.composed_steps) + " of " + std::to_string(run.retired) + ")");
      require(run.state.rip == fixed_code + item.loop.bytes.size(), std::string("the loop did not reach its exit: ") + item.name);
      (void)started;
      std::cout << "COMPOSER_DEDUCED " << (translated ? "translated " : "interpreted ") << item.name << ": "
                << run.retired << " instructions, " << run.stats.composed_steps << " resolved by the composed law\n";
    }
  }
}

// Random loops over the whole stated instruction set, against single steps.
struct Tally { std::uint64_t cases = 0, entered = 0, composed = 0, composed_steps = 0, older = 0, executed = 0; };
Tally random_loops(std::uint64_t seed, unsigned cases, bool translated, bool composer_first) {
  PcMachine fast, scalar;
  boot(fast, translated);
  boot(scalar, false);
  fast.cpu.set_composer_first(composer_first);
  Random random{seed};
  Tally tally;
  for (unsigned i = 0; i < cases; ++i) {
    Asm a;
    const unsigned counter = pick(random);
    unsigned bound = pick(random);
    while (bound == counter) bound = pick(random);
    const unsigned operations = 1 + unsigned(random.below(5));
    // Mostly bodies that leave the counter and the bound alone; sometimes anything goes.
    const bool tidy = random.chance(80);
    bool flagged = false;
    for (unsigned k = 0; k < operations; ++k) {
      unsigned destination = pick(random), source = pick(random);
      while (tidy && (destination == counter || destination == bound)) destination = pick(random);
      while (tidy && random.chance(70) && source == counter) source = pick(random);
      random_operation(a, random, destination, source, flagged);
    }
    const bool wide = random.chance(70);
    std::uint64_t step = 1;
    unsigned exit = unsigned(random.below(3));
    if (exit == 0) { a.inc_dec(counter, wide, true); a.jcc_back(5); }
    else if (exit == 1) { step = 1 + random.below(9); a.ri(5, counter, std::int8_t(step), wide); a.jcc_back(5); }
    else { step = 1 + random.below(9); a.ri(0, counter, std::int8_t(step), wide); a.rr(0x39, counter, bound, wide); a.jcc_back(random.chance(50) ? 2 : 5); }
    std::array<std::uint64_t, 16> regs;
    for (auto& value : regs) value = random.chance(30) ? random.below(64) : random.next();
    regs[Cpu::ESP] = stack;
    const auto rounds = 1 + random.below(random.chance(50) ? 300 : 30000);
    if (exit == 2) regs[counter] = regs[bound] - rounds * step;
    else regs[counter] = rounds * step;
    if (!wide) regs[counter] = (regs[counter] & 0xffffffffULL) | (random.next() << 32);
    unsigned budget;
    switch (random.below(4)) {
      case 0: budget = 1 + unsigned(random.below(a.count * 8)); break;
      case 1: budget = a.count * unsigned(4 + random.below(200)) + unsigned(random.below(a.count)); break;
      default: budget = 1U << 16;
    }
    ++tally.cases;
    Run run;
    const auto before = fast.cpu.evolution_stats();
    try {
      if (!run_loop(fast, scalar, {a.out, a.count}, regs, budget, pool + (i % slots) * slot_bytes, run, translated)) continue;
    } catch (const std::exception& error) {
      throw std::runtime_error("seed " + std::to_string(seed) + " case " + std::to_string(i) + " " + error.what());
    }
    ++tally.entered;
    if (run.stats.composed_batches != before.composed_batches) {
      ++tally.composed;
      tally.composed_steps += run.stats.composed_steps - before.composed_steps;
    } else if (run.stats.compare_exit_batches != before.compare_exit_batches) {
      ++tally.older;
    } else {
      ++tally.executed;
    }
  }
  std::cout << "COMPOSER_RANDOM_LOOPS " << (translated ? "translated" : "interpreted")
            << (composer_first ? " composer_first" : " older_laws_first") << " seed=0x" << std::hex << seed
            << std::dec << " cases=" << tally.cases << " entered=" << tally.entered << " composed=" << tally.composed
            << " steps_resolved=" << tally.composed_steps << " by_laplace_10=" << tally.older << " executed="
            << tally.executed << '\n';
  return tally;
}

// How the cost of a resolution grows with the rounds it stands for.
void scalability() {
  enum { rax = 0, rcx = 1, rdx = 2, rbx = 3 };
  Asm affine; affine.rr(0x01, rax, rax, true); affine.rr(0x01, rax, rbx, true); affine.inc_dec(rcx, true, true); affine.jcc_back(5);
  Asm bits; bits.rr(0x89, rdx, rax, true); bits.shift(4, rdx, 13, true); bits.shift(0, rax, 7, true); bits.rr(0x31, rax, rdx, true);
  bits.inc_dec(rcx, true, true); bits.jcc_back(5);
  for (const auto& [name, code] : {std::pair<const char*, Asm*>{"affine", &affine}, {"binary", &bits}}) {
    const auto block = arm64::decode(code->out.data(), unsigned(code->out.size()), fixed_code);
    const auto plan = lp::Plan::compile(laws::block_law(block));
    require(plan.resolvable(), std::string("no plan for the scalability loop: ") + name);
    std::cout << "COMPOSER_SCALE " << name << " places affine=" << plan.affine_places() << " binary=" << plan.bit_places()
              << " transient=" << plan.transient_places() << " nodes=" << plan.law().graph.size() << " ns_per_resolution:";
    for (std::uint64_t rounds = 1000; rounds <= 1000000000ULL; rounds *= 1000) {
      std::array<std::uint64_t, 16> regs{}, after{};
      regs[rax] = 3; regs[rbx] = 5; regs[rcx] = rounds;
      const unsigned repeats = 200;
      unsigned answered = 0;
      const auto start = std::chrono::steady_clock::now();
      for (unsigned i = 0; i < repeats; ++i) {
        after = regs;
        answered = laws::resolve_registers(plan, regs.data(), after, unsigned(rounds), 4);
      }
      const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
      // A resolution that would cost more than the rounds themselves is declined, and that is an answer too.
      require(answered == rounds || (answered == 0 && rounds < 1000000), "the scalability loop was not resolved whole");
      std::cout << " rounds=" << rounds << ":" << (answered ? std::to_string(ns / repeats) : "declined(" + std::to_string(ns / repeats) + ")");
    }
    std::cout << '\n';
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const unsigned cases = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 0)) : 4000;
    for (const std::uint64_t seed : {0x11ULL, 0xabcdeULL}) composed_law_is_the_block(seed, cases * 3);
    deduced_laws();
    scalability();
    Tally interpreted, translated;
    for (const std::uint64_t seed : {0x3ULL, 0x1234ULL, 0xfeedULL}) {
      const auto tally = random_loops(seed, cases, false, seed != 0x3ULL);
      interpreted.entered += tally.entered;
      interpreted.composed += tally.composed;
    }
    require(interpreted.composed * 10 > interpreted.entered, "too few random loops were resolved by the composer");
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    for (const std::uint64_t seed : {0x5ULL, 0x4321ULL, 0xbeefULL}) {
      const auto tally = random_loops(seed, cases, true, seed != 0x5ULL);
      translated.entered += tally.entered;
      translated.composed += tally.composed;
    }
    require(translated.composed * 40 > translated.entered, "too few translated loops were resolved by the composer");
#endif
    std::cout << "LAW_COMPOSER_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "LAW_COMPOSER_FAIL " << error.what() << '\n';
    return 1;
  }
}
