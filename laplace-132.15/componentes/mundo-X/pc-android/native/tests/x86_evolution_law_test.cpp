// Laplace 10: a loop that counts to a bound is answered from the law Ether
// describes, not by running or observing its rounds. Every answer here is
// compared with the same processor executing the loop one instruction at a time.
#include "../pc_machine.hpp"

#include <algorithm>
#include <array>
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
using Law = arm64::RegisterStateVector;

constexpr std::uint64_t pool = 0x40000, slot_bytes = 64, slots = 2048;
constexpr std::uint64_t fixed_code = 0xa000, irq_handler = 0xc000, idt = 0xd000, stack = 0x19000;
std::uint64_t checks = 0;

void require(bool value, const std::string& message) {
  ++checks;
  if (!value) throw std::runtime_error(message);
}

struct Random {
  std::uint64_t state;
  std::uint64_t next() noexcept {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545f4914f6cdd1dULL;
  }
  std::uint64_t below(std::uint64_t bound) noexcept { return next() % bound; }
  bool chance(unsigned percent) noexcept { return below(100) < percent; }
};

using Bytes = std::vector<std::uint8_t>;

void rex(Bytes& out, bool wide, bool always, unsigned reg, unsigned rm) {
  const auto prefix = std::uint8_t(0x40 | (wide ? 8 : 0) | (reg >= 8 ? 4 : 0) | (rm >= 8 ? 1 : 0));
  if (prefix != 0x40 || always) out.push_back(prefix);
}
std::uint8_t direct(unsigned reg, unsigned rm) { return std::uint8_t(0xc0 | ((reg & 7) << 3) | (rm & 7)); }
void literal(Bytes& out, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) out.push_back(std::uint8_t(value >> (8 * i)));
}

void inc_dec(Bytes& out, unsigned reg, bool wide, bool decrement) {
  rex(out, wide, false, 0, reg);
  out.push_back(0xff);
  out.push_back(direct(decrement ? 1 : 0, reg));
}
// ADD or SUB destination,source at 1, 4 or 8 bytes, in either encoding direction.
void add_sub(Bytes& out, unsigned destination, unsigned source, unsigned width, bool subtract, bool reg_first) {
  const unsigned reg = reg_first ? destination : source, rm = reg_first ? source : destination;
  rex(out, width == 8, width == 1, reg, rm);
  out.push_back(std::uint8_t((subtract ? 0x28 : 0x00) | (reg_first ? 2 : 0) | (width == 1 ? 0 : 1)));
  out.push_back(direct(reg, rm));
}
void add_sub_literal(Bytes& out, unsigned destination, unsigned width, bool subtract, std::uint32_t value,
                     bool wide_literal) {
  rex(out, width == 8, width == 1, 0, destination);
  out.push_back(width == 1 ? 0x80 : wide_literal ? 0x81 : 0x83);
  out.push_back(direct(subtract ? 5 : 0, destination));
  literal(out, value, width != 1 && wide_literal ? 4 : 1);
}
void move(Bytes& out, unsigned destination, unsigned source, bool wide, bool reg_first) {
  const unsigned reg = reg_first ? destination : source, rm = reg_first ? source : destination;
  rex(out, wide, false, reg, rm);
  out.push_back(reg_first ? 0x8b : 0x89);
  out.push_back(direct(reg, rm));
}
void move_literal(Bytes& out, unsigned destination, bool wide, std::uint32_t value) {
  rex(out, wide, false, 0, destination);
  out.push_back(0xc7);
  out.push_back(direct(0, destination));
  literal(out, value, 4);
}
// CMP left,right at 1, 2, 4 or 8 bytes.
void compare(Bytes& out, unsigned left, unsigned right, unsigned width, bool reg_first) {
  const unsigned reg = reg_first ? left : right, rm = reg_first ? right : left;
  if (width == 2) out.push_back(0x66);
  rex(out, width == 8, width == 1, reg, rm);
  out.push_back(std::uint8_t(0x38 | (reg_first ? 2 : 0) | (width == 1 ? 0 : 1)));
  out.push_back(direct(reg, rm));
}
void compare_literal(Bytes& out, unsigned left, unsigned width, std::uint32_t value, bool wide_literal) {
  if (width == 2) out.push_back(0x66);
  rex(out, width == 8, width == 1, 0, left);
  out.push_back(width == 1 ? 0x80 : wide_literal ? 0x81 : 0x83);
  out.push_back(direct(7, left));
  literal(out, value, width == 1 || !wide_literal ? 1 : width == 2 ? 2 : 4);
}
// A prefetch or a long NOP with a random memory operand. The address may be
// unmapped or non-canonical: a hint never touches it.
void hint(Bytes& out, Random& random) {
  static constexpr unsigned bases[]{0, 1, 2, 3, 6, 7};
  const bool nop = random.chance(35);
  if (nop && random.chance(40)) out.push_back(0x66);
  const unsigned base = bases[random.below(6)] + (random.chance(30) ? 8 : 0);
  const unsigned index = bases[random.below(6)] + (random.chance(30) ? 8 : 0);
  const unsigned mod = unsigned(random.below(3)), group = nop ? 0 : unsigned(random.below(4));
  const bool sib = random.chance(40);
  const auto prefix = std::uint8_t(0x40 | (base >= 8 ? 1 : 0) | (sib && index >= 8 ? 2 : 0));
  if (prefix != 0x40) out.push_back(prefix);
  out.push_back(0x0f);
  out.push_back(nop ? 0x1f : 0x18);
  out.push_back(std::uint8_t((mod << 6) | (group << 3) | (sib ? 4 : base & 7)));
  if (sib) out.push_back(std::uint8_t((random.below(4) << 6) | ((index & 7) << 3) | (base & 7)));
  literal(out, random.next(), mod == 1 ? 1 : mod == 2 ? 4 : 0);
}

// Jcc back to the first byte.
void branch_back(Bytes& out, unsigned condition, bool near) {
  if (near) {
    out.push_back(0x0f);
    out.push_back(std::uint8_t(0x80 | condition));
    literal(out, std::uint32_t(0) - std::uint32_t(out.size() + 4), 4);
  } else {
    out.push_back(std::uint8_t(0x70 | condition));
    out.push_back(std::uint8_t(0 - (out.size() + 1)));
  }
}

void boot(PcMachine& machine, bool translated, bool accelerated = true) {
  machine.boot_long_mode_demo();
  machine.run(4000);
  auto& cpu = machine.cpu;
  require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
  cpu.halted = false;
  cpu.eip = fixed_code;
  cpu.regs[Cpu::ESP] = stack;
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks(translated);
  if (accelerated) machine.enable_boot_acceleration();
}

struct State {
  std::array<std::uint64_t, 16> regs;
  std::uint64_t rip, steps;
  std::uint32_t flags;
  bool halted;
  bool operator==(const State& other) const {
    return regs == other.regs && rip == other.rip && steps == other.steps && flags == other.flags &&
        halted == other.halted;
  }
};
State capture(const Cpu& cpu) { return {cpu.regs, cpu.eip, cpu.instructions, cpu.eflags, cpu.halted}; }

std::string describe(const Bytes& bytes, const State& fast, const State& scalar) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string text = " code=";
  for (const auto byte : bytes) {
    text += digits[byte >> 4];
    text += digits[byte & 15];
  }
  text += " rip=" + std::to_string(fast.rip) + "/" + std::to_string(scalar.rip) +
      " steps=" + std::to_string(fast.steps) + "/" + std::to_string(scalar.steps) +
      " flags=" + std::to_string(fast.flags) + "/" + std::to_string(scalar.flags);
  for (unsigned i = 0; i < 16; ++i)
    if (fast.regs[i] != scalar.regs[i])
      text += " r" + std::to_string(i) + "=" + std::to_string(fast.regs[i]) + "/" + std::to_string(scalar.regs[i]);
  return text;
}

// What the decoder hands over is the law. These are its shape and its limits.
void law_contract() {
  const auto law_of = [](const Bytes& bytes) {
    const auto block = arm64::decode(bytes.data(), unsigned(bytes.size()), fixed_code);
    require(block.size == bytes.size() && block.repeats && block.register_only, "the fixture is not a register loop");
    return Law::build(block);
  };
  // ADD RAX,40h; CMP RAX,RCX; JB: the shape of the kernel's passes over a range.
  const auto range = law_of({0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc1, 0x72,0xf7});
  require(range.compare_exit && range.exit_static && !range.exit_mirrored && range.exit_step == 0x40 &&
              range.written_registers == 1U && range.counter == Law::kRegisters,
          "a pass over a range must be a counting law with a known step");
  // CMP RCX,RAX; JA: the same loop with the bound written first.
  const auto mirrored = law_of({0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc8, 0x77,0xf7});
  require(mirrored.compare_exit && mirrored.exit_mirrored && mirrored.exit_step == 0x40,
          "the counter on the right of the compare is the same law");
  // ADD RAX,RDX: the step is a register that stays, known only when the loop is met.
  const auto by_register = law_of({0x48,0x01,0xd0, 0x48,0x3b,0xc1, 0x72,0xf8});
  require(by_register.compare_exit && !by_register.exit_static, "a register step is a law without a literal step");
  // DEC ECX; CMP ECX,EDX; JG, and a byte counter compared as a byte.
  require(law_of({0xff,0xc9, 0x3b,0xca, 0x7f,0xfa}).exit_step == UINT64_MAX, "a dword countdown to a bound");
  require(law_of({0x40,0x80,0xc0,0x03, 0x40,0x3a,0xc1, 0x72,0xf7}).compare_exit, "a byte counter under a byte compare");

  // Not a law: the bound moves; a dword counter read as a qword; a byte
  // counter read as a dword; a register written at two widths; a shift.
  require(!law_of({0x48,0xff,0xc0, 0x48,0xff,0xc1, 0x48,0x3b,0xc1, 0x72,0xf5}).compare_exit, "a moving bound");
  require(!law_of({0xff,0xc0, 0x48,0x3b,0xc1, 0x72,0xf9}).compare_exit, "a dword counter compared as a qword");
  require(!law_of({0x40,0x80,0xc0,0x03, 0x3b,0xc1, 0x72,0xf8}).compare_exit, "a byte counter compared as a dword");
  require(!law_of({0xff,0xc0, 0x48,0x01,0xc3, 0x3b,0xc1, 0x72,0xf7}).compare_exit, "a dword counter added as a qword");
  require(!law_of({0xff,0xc0, 0x48,0xff,0xc0, 0x48,0x3b,0xc1, 0x72,0xf6}).compare_exit, "one register at two widths");
  require(!law_of({0x48,0xd1,0xe0, 0x48,0x3b,0xc1, 0x72,0xf8}).compare_exit, "a shift is not a constant step");

  // The count of rounds that take the branch, against plain counting.
  Random random{0x9e3779b97f4a7c15ULL};
  static constexpr unsigned conditions[]{2, 3, 5, 6, 7, 12, 13, 14, 15};
  for (unsigned i = 0; i < 200000; ++i) {
    const unsigned bits = 4;  // a ring small enough to walk all the way round
    const auto condition = conditions[random.below(9)];
    const auto value = random.below(16), step = random.below(16), bound = random.below(16);
    const auto taken = [&](std::uint64_t current) {
      const auto left = std::int64_t(current << 60) >> 60, right = std::int64_t(bound << 60) >> 60;
      switch (condition) {
        case 2: return current < bound;
        case 3: return current >= bound;
        case 5: return current != bound;
        case 6: return current <= bound;
        case 7: return current > bound;
        case 12: return left < right;
        case 13: return left >= right;
        case 14: return left <= right;
        default: return left > right;
      }
    };
    std::uint64_t truth = 0, current = value;
    while (truth < 64 && taken(current)) {
      ++truth;
      current = (current + step) & 15;
    }
    const auto answer = Law::leading_taken(condition, value, step, bound, bits);
    // Never beyond the truth.
    require(answer <= truth, "the law counted a round whose branch is not taken");
    // And exactly the rounds that lie between the start and the bound when
    // the counter walks toward it: counted here on plain integers, which do
    // not wrap, in the order the condition uses.
    const bool is_signed = condition >= 12;
    const unsigned order = !is_signed ? condition : condition == 12 ? 2 : condition == 13 ? 3 : condition == 14 ? 6 : 7;
    const auto start = std::int64_t(is_signed ? value ^ 8 : value), limit = std::int64_t(is_signed ? bound ^ 8 : bound);
    const bool up = step && step < 8;
    const auto stride = std::int64_t(up ? step : (16 - step) & 15);
    const bool toward = step && (order == 2 || order == 6 ? up : order == 3 || order == 7 ? !up : true);
    if (!toward) continue;
    std::uint64_t expected = 0;
    if (order == 5) {
      const auto distance = std::int64_t((up ? bound - value : value - bound) & 15);
      for (std::int64_t walked = 0; walked < distance; walked += stride) ++expected;
    } else {
      for (auto position = start; position >= 0 && position <= 15; position += up ? stride : -stride) {
        const bool goes_on = order == 2 ? position < limit : order == 6 ? position <= limit
            : order == 7 ? position > limit : position >= limit;
        if (!goes_on) break;
        ++expected;
      }
    }
    require(answer == expected, "the law miscounted a walk toward its bound: cond=" + std::to_string(condition) +
                                    " v=" + std::to_string(value) + " s=" + std::to_string(step) + " b=" +
                                    std::to_string(bound) + " answer=" + std::to_string(answer) + " expected=" +
                                    std::to_string(expected));
  }
}

// Prefetch and the long NOP are hints. Ether hands them over as nothing to
// do, so a loop that walks a range only to prefetch it is a register loop.
void hint_contract() {
  const auto decode = [](const Bytes& bytes) { return arm64::decode(bytes.data(), unsigned(bytes.size()), fixed_code); };
  // PREFETCHNTA [RAX]; ADD RAX,40h; CMP RAX,RCX; JB: 182 places in ntoskrnl 19041 have this shape.
  const Bytes pass{0x0f,0x18,0x00, 0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc1, 0x72,0xf4};
  const auto block = decode(pass);
  require(block.count == 4 && block.size == pass.size() && block.repeats && block.register_only &&
              block.instructions[0].kind == arm64::Instruction::Nop && block.instructions[0].end == 3,
          "the prefetch pass must decode whole, as a loop over registers");
  const auto law = Law::build(block);
  require(law.compare_exit && law.exit_static && law.exit_step == 0x40, "the prefetch pass must be a counting law");
  struct Shape { Bytes bytes; unsigned length; };
  const Shape accepted[]{
      {{0x0f,0x18,0x4c,0x01,0x40, 0x90}, 5},                       // PREFETCHT0 [RCX+RAX+40h]
      {{0x0f,0x18,0x84,0x08,0x00,0x01,0x00,0x00, 0x90}, 8},        // PREFETCHNTA [RAX+RCX+100h]
      {{0x0f,0x18,0x0d,0x10,0x00,0x00,0x00, 0x90}, 7},             // PREFETCHT0 [RIP+10h]
      {{0x41,0x0f,0x18,0x14,0x24, 0x90}, 5},                       // PREFETCHT1 [R12]
      {{0x0f,0x18,0x04,0x25,0x00,0x10,0x00,0x00, 0x90}, 8},        // PREFETCHNTA [1000h]
      {{0x0f,0x1f,0x00, 0x90}, 3},                                 // NOP [RAX]
      {{0x0f,0x1f,0x44,0x00,0x00, 0x90}, 5},                       // NOP [RAX+RAX+0]
      {{0x66,0x0f,0x1f,0x44,0x00,0x00, 0x90}, 6},                  // NOP word [RAX+RAX+0]
      {{0x0f,0x1f,0x80,0x00,0x00,0x00,0x00, 0x90}, 7},             // NOP [RAX+0]
      {{0x0f,0x1f,0xc0, 0x90}, 3},                                 // NOP EAX
      {{0x66,0x90, 0x90}, 2}};                                     // the two-byte NOP
  for (const auto& shape : accepted) {
    const auto decoded = decode(shape.bytes);
    require(decoded.count == 2 && decoded.instructions[0].kind == arm64::Instruction::Nop &&
                decoded.instructions[0].end == shape.length && decoded.register_only,
            "a hint was not decoded with its own length");
  }
  // What the interpreter refuses is not taken: a register operand, a reserved
  // hint group, a reserved NOP group, and bytes cut short.
  for (const Bytes& refused : {Bytes{0x0f,0x18,0xc0, 0x90}, Bytes{0x0f,0x18,0x20, 0x90}, Bytes{0x0f,0x1f,0x48,0x00, 0x90},
                               Bytes{0x0f,0x18,0x84,0x08,0x00}, Bytes{0x0f,0x18}})
    require(decode(refused).count == 0, "an encoding the interpreter refuses was taken as a hint");

  // The pass over a range that is not mapped at all: no fault, same state as single steps.
  PcMachine fast, scalar;
  for (auto* machine : {&fast, &scalar}) {
    boot(*machine, false);
    auto& cpu = machine->cpu;
    cpu.memory.write_block(fixed_code, pass.data(), pass.size());
    cpu.regs[Cpu::EAX] = 0xffff900000000000ULL;
    cpu.regs[Cpu::ECX] = 0xffff900000000000ULL + 0x40 * 4096;
    cpu.eflags = 2 | Cpu::IF;
    for (unsigned i = 0; i < 4; ++i) require(cpu.step() == StepResult::Executed, "a prefetch faulted");
    require(cpu.eip == fixed_code, "the first prefetch round must take the branch");
  }
  const auto retired = fast.cpu.try_state_vector_batch(1U << 20);
  require(retired == 4 * 4095, "the prefetch pass was not answered whole");
  for (unsigned i = 0; i < retired; ++i) require(scalar.cpu.step() == StepResult::Executed, "reference faulted");
  require(capture(fast.cpu) == capture(scalar.cpu) && fast.cpu.eip == fixed_code + pass.size() &&
              fast.cpu.evolution_stats().compare_exit_steps == 4 * 4094,
          "the prefetch pass ended in another state");
}

// The loop of the kernel's range passes, with answers known by arithmetic.
void known_answers() {
  const Bytes bytes{0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc1, 0x72,0xf7};  // ADD RAX,40h; CMP RAX,RCX; JB
  const auto run = [&](std::uint64_t rounds, unsigned budget, unsigned expected, std::uint64_t expected_rax,
                       bool leaves) {
    PcMachine fast, scalar;
    for (auto* machine : {&fast, &scalar}) {
      boot(*machine, false);
      auto& cpu = machine->cpu;
      cpu.memory.write_block(fixed_code, bytes.data(), bytes.size());
      cpu.regs[Cpu::EAX] = 0x1000;
      cpu.regs[Cpu::ECX] = 0x1000 + 0x40 * rounds;
      cpu.eflags = 2 | Cpu::IF;
      for (unsigned i = 0; i < 3; ++i) require(cpu.step() == StepResult::Executed, "first round faulted");
      require(cpu.eip == fixed_code, "the first round must take the branch");
    }
    const auto retired = fast.cpu.try_state_vector_batch(budget);
    require(retired == expected, "retired " + std::to_string(retired) + " steps, expected " + std::to_string(expected));
    for (unsigned i = 0; i < retired; ++i) require(scalar.cpu.step() == StepResult::Executed, "reference faulted");
    require(capture(fast.cpu) == capture(scalar.cpu), "a known loop ended in another state");
    require(fast.cpu.regs[Cpu::EAX] == expected_rax && (fast.cpu.eip == fixed_code + bytes.size()) == leaves,
            "a known loop ended at another round");
    const auto& stats = fast.cpu.evolution_stats();
    require(stats.compare_exit_batches == 1 && stats.compare_exit_steps == expected - 3,
            "the law did not account for the rounds it answered");
  };
  // 1000 rounds in all: one executed to reach the back edge, 999 left.
  run(1000, 1U << 20, 3 * 999, 0x1000 + 0x40 * 1000, true);
  // A grant of 100 rounds and two instructions stops after exactly 100 rounds, inside the loop.
  run(1000, 3 * 100 + 2, 3 * 100, 0x1000 + 0x40 * 101, false);
  // A million rounds cost the same as a thousand.
  run(1000000, 1U << 30, 3 * 999999, 0x1000 + 0x40 * 1000000ULL, true);

  // What is not answered says why. Three rounds left: too few. A sum that doubles: no fixed step.
  const auto declined = [](const Bytes& loop, std::uint64_t rax, std::uint64_t rcx, std::uint64_t rdx) {
    PcMachine machine;
    boot(machine, false);
    auto& cpu = machine.cpu;
    cpu.memory.write_block(fixed_code, loop.data(), loop.size());
    cpu.regs[Cpu::EAX] = rax;
    cpu.regs[Cpu::ECX] = rcx;
    cpu.regs[Cpu::EDX] = rdx;
    cpu.eflags = 2 | Cpu::IF;
    const auto block = arm64::decode(loop.data(), unsigned(loop.size()), fixed_code);
    for (unsigned i = 0; i < block.count; ++i) require(cpu.step() == StepResult::Executed, "first round faulted");
    require(cpu.eip == fixed_code, "the first round must take the branch");
    cpu.try_state_vector_batch(1U << 20);
    return cpu.evolution_stats();
  };
  const auto few = declined(bytes, 0x1000, 0x1000 + 0x40 * 4, 0);
  require(few.few_rounds == 1 && few.not_fixed_step == 0 && few.compare_exit_batches == 0,
          "a loop with three rounds left must be turned away as too short");
  // ADD RDX,RDX; ADD RAX,RDX; CMP RAX,RCX; JB
  const auto doubling = declined({0x48,0x01,0xd2, 0x48,0x01,0xd0, 0x48,0x3b,0xc1, 0x72,0xf5}, 0, UINT64_MAX >> 1, 1);
  require(doubling.not_fixed_step == 1 && doubling.few_rounds == 0 && doubling.compare_exit_batches == 0,
          "a doubling step must be turned away as not fixed");
}

struct Case {
  Bytes bytes;
  unsigned count = 0;
  std::array<std::uint64_t, 16> regs{};
  std::uint32_t flags = 2;
  unsigned budget = 0;
};

constexpr unsigned usable[]{0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
constexpr unsigned conditions[]{2, 3, 5, 6, 7, 12, 13, 14, 15};

std::uint64_t edge_value(Random& random) {
  switch (random.below(8)) {
    case 0: return random.below(64);
    case 1: return UINT64_MAX - random.below(64);
    case 2: return (std::uint64_t{1} << 63) + random.below(64) - 32;
    case 3: return (std::uint64_t{1} << 31) + random.below(64) - 32;
    case 4: return (std::uint64_t{1} << 32) + random.below(64) - 32;
    case 5: return random.next() & 0xffffffffULL;
    default: return random.next();
  }
}

// A counting loop with a random body. `tidy` cases keep to the law's widths
// so most of them are answered; the others mix widths and registers freely
// and must be turned away or executed, never answered wrongly.
Case make_case(Random& random) {
  Case test;
  const bool tidy = random.chance(70);
  const auto pick = [&] { return usable[random.below(std::size(usable))]; };
  const unsigned moving = pick();
  unsigned bound = pick();
  while (bound == moving) bound = pick();
  static constexpr unsigned widths[]{1, 4, 8};
  const unsigned body_width = random.chance(55) ? 8 : random.chance(80) ? 4 : 1;
  const auto width_for = [&] { return tidy ? body_width : widths[random.below(3)]; };
  const unsigned operations = 1 + unsigned(random.below(4));
  const unsigned stepping = unsigned(random.below(operations));
  auto& out = test.bytes;
  for (unsigned i = 0; i < operations; ++i) {
    const auto width = width_for();
    if (random.chance(15)) {
      hint(out, random);
      ++test.count;
    }
    if (i == stepping) {
      // The operation that moves the counter.
      switch (random.below(width == 1 ? 3 : 4)) {
        case 0: add_sub_literal(out, moving, width, random.chance(50), std::uint32_t(1 + random.below(100)),
                                random.chance(30)); break;
        case 1: {
          unsigned source = pick();
          while (tidy && (source == moving || source == bound)) source = pick();
          add_sub(out, moving, source, width, random.chance(50), random.chance(50));
          break;
        }
        case 2: add_sub_literal(out, moving, width, random.chance(50), std::uint32_t(random.next()), true); break;
        default: inc_dec(out, moving, width == 8, random.chance(50)); break;
      }
    } else {
      unsigned destination = pick();
      while (tidy && (destination == moving || destination == bound)) destination = pick();
      const unsigned source = pick();
      switch (random.below(width == 1 ? 3 : 7)) {
        case 0: add_sub(out, destination, source, width, random.chance(50), random.chance(50)); break;
        case 1: add_sub_literal(out, destination, width, random.chance(50), std::uint32_t(random.next()),
                                random.chance(50)); break;
        case 2: out.push_back(0x90); break;
        case 3: move(out, destination, source, width == 8, random.chance(50)); break;
        case 4: move_literal(out, destination, width == 8, std::uint32_t(random.next())); break;
        default: inc_dec(out, destination, width == 8, random.chance(50)); break;
      }
    }
    ++test.count;
  }
  static constexpr unsigned compare_widths[]{1, 2, 4, 8};
  unsigned compare_width = tidy ? body_width : compare_widths[random.below(4)];
  if (tidy && random.chance(25)) compare_width = compare_widths[random.below(body_width == 8 ? 4 : body_width == 4 ? 3 : 1)];
  const bool literal_bound = random.chance(25);
  const std::uint32_t literal_value = random.chance(50) ? std::uint32_t(random.below(256)) : std::uint32_t(random.next());
  const bool wide_literal = random.chance(50);
  const bool mirrored = !literal_bound && random.chance(30);
  if (literal_bound) compare_literal(out, moving, compare_width, literal_value, wide_literal);
  else if (mirrored) compare(out, bound, moving, compare_width, random.chance(50));
  else compare(out, moving, bound, compare_width, random.chance(50));
  const auto condition = conditions[random.below(std::size(conditions))];
  branch_back(out, condition, random.chance(20));
  test.count += 2;

  for (auto& value : test.regs) value = edge_value(random);
  test.regs[Cpu::ESP] = stack;
  // Usually start a known distance from the bound, on the side that keeps
  // the loop going, so that many rounds lie ahead. Otherwise leave it to chance.
  if (random.chance(75)) {
    const auto bits = compare_width * 8;
    const auto mask = bits == 64 ? UINT64_MAX : (std::uint64_t{1} << bits) - 1;
    const auto limit = literal_bound ? std::uint64_t(std::int64_t(std::int32_t(literal_value))) : test.regs[bound];
    const auto rounds = 1 + random.below(random.chance(50) ? 200 : 20000);
    const auto stride = 1 + random.below(random.chance(70) ? 16 : 4096);
    const auto far = rounds * stride + random.below(stride);
    const auto start = random.chance(50) ? limit - far : limit + far;
    test.regs[moving] = (test.regs[moving] & ~mask) | (start & mask);
  }
  static constexpr std::uint32_t flag_bits[]{Cpu::CF, 0x4, 0x10, 0x40, 0x80, Cpu::DF, 0x800};
  for (const auto bit : flag_bits) if (random.chance(50)) test.flags |= bit;
  test.flags |= Cpu::IF;
  switch (random.below(5)) {
    case 0: test.budget = 1 + unsigned(random.below(test.count * 6)); break;
    case 1: test.budget = test.count * unsigned(4 + random.below(60)) + unsigned(random.below(test.count)); break;
    case 2: test.budget = unsigned(random.below(1U << 13)); break;
    default: test.budget = 1U << 15; break;  // the reference walks every granted step
  }
  return test;
}

void load(Cpu& cpu, const Case& test, std::uint64_t address) {
  cpu.memory.write_block(address, test.bytes.data(), test.bytes.size());
  cpu.regs = test.regs;
  cpu.eflags = test.flags;
  cpu.eip = address;
  cpu.halted = false;
}

struct Tally {
  std::uint64_t cases = 0, entered = 0, answered = 0, answered_steps = 0, executed = 0, declined = 0;
};

// The interpreter's batch against the interpreter's single steps.
Tally interpreted_differential(std::uint64_t seed, unsigned cases) {
  PcMachine fast, scalar;
  boot(fast, false);
  boot(scalar, false);
  Random random{seed};
  Tally tally;
  for (unsigned i = 0; i < cases; ++i) {
    const auto test = make_case(random);
    const auto address = pool + (i % slots) * slot_bytes;
    load(fast.cpu, test, address);
    load(scalar.cpu, test, address);
    ++tally.cases;
    bool looping = true;
    for (unsigned step = 0; step < test.count; ++step) {
      const auto a = fast.cpu.step(), b = scalar.cpu.step();
      require(a == StepResult::Executed && b == StepResult::Executed, "a generated loop faulted in its first round");
    }
    looping = fast.cpu.eip == address;
    require(capture(fast.cpu) == capture(scalar.cpu), "two interpreters disagree before any batch");
    if (!looping) continue;
    ++tally.entered;
    const auto before = capture(fast.cpu);
    const auto answered_before = fast.cpu.evolution_stats().compare_exit_batches;
    const auto steps_before = fast.cpu.evolution_stats().compare_exit_steps;
    const auto retired = fast.cpu.try_state_vector_batch(test.budget);
    require(retired <= test.budget, "a batch retired more than its grant");
    if (!retired) {
      ++tally.declined;
      require(capture(fast.cpu) == before, "a declined batch changed the processor");
      continue;
    }
    for (unsigned step = 0; step < retired; ++step)
      require(scalar.cpu.step() == StepResult::Executed, "the reference faulted");
    const auto left = capture(fast.cpu), right = capture(scalar.cpu);
    require(left == right, "seed " + std::to_string(seed) + " case " + std::to_string(i) +
                               " differs from single steps:" + describe(test.bytes, left, right));
    if (fast.cpu.evolution_stats().compare_exit_batches != answered_before) {
      ++tally.answered;
      tally.answered_steps += fast.cpu.evolution_stats().compare_exit_steps - steps_before;
    } else {
      ++tally.executed;
    }
  }
  return tally;
}

#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
// The translated block's answer against the interpreter's single steps. This
// is the path Windows code takes: the real JIT, with the last round native.
Tally translated_differential(std::uint64_t seed, unsigned cases) {
  PcMachine native, scalar;
  boot(native, true);
  boot(scalar, false);
  Random random{seed};
  Tally tally;
  for (unsigned i = 0; i < cases; ++i) {
    auto test = make_case(random);
    const auto address = pool + (i % slots) * slot_bytes;
    load(native.cpu, test, address);
    load(scalar.cpu, test, address);
    ++tally.cases;
    const auto before = capture(native.cpu);
    const auto answered_before = native.cpu.evolution_stats().compare_exit_batches;
    const auto steps_before = native.cpu.evolution_stats().compare_exit_steps;
    const auto retired = native.cpu.try_ether_arm64_block(test.budget);
    require(retired <= test.budget, "a translated block retired more than its grant");
    if (!retired) {
      ++tally.declined;
      require(capture(native.cpu) == before, "a declined block changed the processor");
      continue;
    }
    ++tally.entered;
    for (unsigned step = 0; step < retired; ++step)
      require(scalar.cpu.step() == StepResult::Executed, "the reference faulted");
    // Flags a translated block leaves pending are settled before they are compared.
    native.cpu.materialize_ether_flags();
    const auto left = capture(native.cpu), right = capture(scalar.cpu);
    require(left == right, "seed " + std::to_string(seed) + " case " + std::to_string(i) +
                               " differs from single steps (translated):" + describe(test.bytes, left, right));
    if (native.cpu.evolution_stats().compare_exit_batches != answered_before) {
      ++tally.answered;
      tally.answered_steps += native.cpu.evolution_stats().compare_exit_steps - steps_before;
    } else {
      ++tally.executed;
    }
  }
  return tally;
}
#endif

void gate(PcMachine& machine, unsigned vector) {
  auto& cpu = machine.cpu;
  cpu.idtr = {0xfff, idt};
  cpu.write64(idt + vector * 16, irq_handler | (0x18ULL << 16) | (0x8eULL << 40));
  cpu.write64(idt + vector * 16 + 8, 0);
}

// Time. The loop is long, a device deadline falls in the middle of it and an
// interrupt is delivered there; afterwards the guest reads its clock. With
// the law and without it the interrupt must arrive at the same instruction,
// with the same registers, and the clock must read the same.
void time_contract() {
  struct Outcome {
    State state;
    std::uint64_t irq_rip = 0, irq_step = 0, irq_rax = 0, ticks = 0, answered = 0, answered_steps = 0;
  };
  enum class Mode { Law, WithoutLaw, SingleSteps };
  const auto run = [](Mode mode, unsigned deadline) {
    PcMachine machine;
    boot(machine, false, mode != Mode::SingleSteps);
    auto& cpu = machine.cpu;
    cpu.set_evolution_law(mode == Mode::Law);
    // ADD RAX,40h; CMP RAX,RCX; JB; RDTSC; HLT
    const Bytes bytes{0x48,0x83,0xc0,0x40, 0x48,0x3b,0xc1, 0x72,0xf7, 0x0f,0x31, 0xf4};
    cpu.memory.write_block(fixed_code, bytes.data(), bytes.size());
    cpu.eip = fixed_code;
    cpu.regs[Cpu::EAX] = 0x1000;
    cpu.regs[Cpu::ECX] = 0x1000 + 0x40 * 50000ULL;
    cpu.regs[Cpu::EBX] = 0;
    cpu.eflags = 2 | Cpu::IF;
    gate(machine, 0x40);
    const std::uint8_t handler[]{0x48,0xff,0xc3, 0x48,0xcf};  // INC RBX; IRETQ
    cpu.memory.write_block(irq_handler, handler, sizeof(handler));
    Outcome outcome;
    const auto start = cpu.instructions;
    machine.device_step_hook = [&] {
      if (++outcome.ticks != deadline) return;
      outcome.irq_rip = cpu.eip;
      outcome.irq_step = cpu.instructions - start;
      outcome.irq_rax = cpu.regs[Cpu::EAX];
      require(cpu.raise_external_irq(0x40), "the interrupt was not accepted at its instant");
    };
    machine.device_batch_limit_hook = [&](unsigned budget) {
      return outcome.ticks < deadline ? std::min(budget, unsigned(deadline - outcome.ticks)) : budget;
    };
    machine.device_batch_advance_hook = [&](unsigned steps) { outcome.ticks += steps; };
    // One call runs a bounded slice of the machine, as its host does.
    for (unsigned slice = 0; slice < 64 && !cpu.halted && !cpu.fault; ++slice) machine.run(50000);
    require(cpu.halted && !cpu.fault, "the timed loop did not reach its HLT");
    outcome.state = capture(cpu);
    outcome.answered = cpu.evolution_stats().compare_exit_batches;
    outcome.answered_steps = cpu.evolution_stats().compare_exit_steps;
    return outcome;
  };
  for (const unsigned deadline : {37U, 3001U, 74999U, 149997U}) {
    const auto with_law = run(Mode::Law, deadline), stepped = run(Mode::SingleSteps, deadline);
    const auto without = run(Mode::WithoutLaw, deadline);
    require(stepped.answered == 0 && without.answered == 0, "a reference machine used the law");
    require(with_law.answered >= 1 && with_law.answered_steps > 100000,
            "the machine did not answer the loop from its law");
    for (const auto* reference : {&stepped, &without}) {
      require(with_law.irq_step == reference->irq_step && with_law.irq_rip == reference->irq_rip &&
                  with_law.irq_rax == reference->irq_rax && reference->irq_step == deadline - 1,
              "the interrupt arrived at another instruction: step " + std::to_string(with_law.irq_step) + "/" +
                  std::to_string(reference->irq_step) + " rax " + std::to_string(with_law.irq_rax) + "/" +
                  std::to_string(reference->irq_rax));
      require(with_law.state == reference->state,
              "the clock or the registers differ after the loop: tsc " +
                  std::to_string(with_law.state.regs[Cpu::EAX]) + "/" + std::to_string(reference->state.regs[Cpu::EAX]));
    }
    require(with_law.state.regs[Cpu::EBX] == 1, "the interrupt handler did not run exactly once");
  }
  std::cout << "EVOLUTION_LAW_TIME same interrupt instant and same clock at 4 deadlines\n";
}

void print(const char* name, std::uint64_t seed, const Tally& tally) {
  std::cout << name << " seed=0x" << std::hex << seed << std::dec << " cases=" << tally.cases
            << " entered=" << tally.entered << " answered_by_law=" << tally.answered
            << " steps_not_executed=" << tally.answered_steps << " executed=" << tally.executed
            << " declined=" << tally.declined << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const unsigned cases = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 0)) : 5000;
    law_contract();
    hint_contract();
    known_answers();
    time_contract();
    Tally total;
    for (const std::uint64_t seed : {0x1aULL, 0x10ad5ULL, 0x5eed0aULL}) {
      const auto tally = interpreted_differential(seed, cases);
      print("EVOLUTION_LAW_INTERPRETED", seed, tally);
      total.answered += tally.answered;
      total.entered += tally.entered;
    }
    require(total.answered * 4 > total.entered, "too few loops were answered by the law for this to be a test of it");
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    Tally native;
    for (const std::uint64_t seed : {0x2bULL, 0x7a11ULL, 0xc0ffeeULL}) {
      const auto tally = translated_differential(seed, cases);
      print("EVOLUTION_LAW_TRANSLATED", seed, tally);
      native.answered += tally.answered;
      native.entered += tally.entered;
    }
    require(native.answered * 20 > native.entered, "too few translated loops were answered by the law");
#endif
    std::cout << "EVOLUTION_LAW_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "EVOLUTION_LAW_FAIL " << error.what() << '\n';
    return 1;
  }
}
