// Ether hands its laws to Laplace.
//
// Ether's decoder already knows what every instruction of its subset does.
// Here each decoded instruction states that as a law in the universal form
// (mundo_x/laplace/law.hpp), and the law of a block is the composition of the
// laws of its instructions, made by the composer and by nothing else. There
// is no second decoder and no list of loop shapes: a block Ether can decode
// is a block whose law can be composed.
//
// Included by x86_ether_arm64.hpp after the decoder.
#pragma once
#include "mundo_x/laplace/law.hpp"
#include "mundo_x/laplace/plan.hpp"

namespace cosmic_pc::ether_laws {
namespace lp = mundo_x::laplace;
using ether_arm64::Block;
using ether_arm64::Instruction;
using ether_arm64::Operand;

constexpr lp::Place register_place(unsigned index) noexcept { return {lp::Space::Register, std::uint16_t(index), 64}; }
// The carry flag apart from the others: INC, DEC and the rotations write one group and not the other.
inline constexpr lp::Place kStatusFlags{lp::Space::Flags, 0, 8}, kCarryFlag{lp::Space::Flags, 1, 1};
// Names of operations kept opaque: their operands are exact, their bits are the processor's.
enum : std::uint32_t { kFlagsOf = 0x100, kConditionOf = 0x200, kConditionalMove = 0x300 };

// The law of a run of decoded instructions: T = I_n o ... o I_1.
inline lp::Law sequence_law(const Instruction* instructions, unsigned count, bool long_mode,
                            lp::Graph::Budget budget = {}) {
  lp::Composer c(budget);
  auto& g = c.graph();
  if (!long_mode) {
    c.barrier();
    return c.finish();
  }
  // Which operation last set each group of flags, so a branch can be stated over its operands.
  struct Producer {
    enum Kind { None, Sub, Add, Logic, Result } kind = None;
    lp::Ref left = lp::kNone, right = lp::kNone, result = lp::kNone;
    unsigned serial = 0;
  };
  Producer status, carry;
  unsigned serial = 0;

  const auto read_register = [&](unsigned index, unsigned bytes, bool high) {
    const auto whole = c.value(register_place(index));
    return bytes == 8 ? whole : g.extract(whole, high ? 8 : 0, bytes * 8);
  };
  // A dword write clears the upper half; a byte or word write keeps the rest.
  const auto write_register = [&](unsigned index, unsigned bytes, bool high, lp::Ref value) {
    const auto old = c.value(register_place(index));
    const auto next = bytes == 8 ? value : bytes == 4 ? g.extend(lp::Op::ZeroExtend, value, 64)
        : high ? g.concat(g.extract(old, 16, 48), g.concat(value, g.extract(old, 0, 8)))
        : g.concat(g.extract(old, bytes * 8, 64 - bytes * 8), value);
    c.assign(register_place(index), next);
  };
  const auto address_of = [&](const Operand& operand) -> lp::Ref {
    if (operand.segment_prefix || operand.stack) return lp::kNone;
    if (operand.reg == Operand::kRipBase) return g.constant(operand.immediate_value, 64);
    auto address = g.constant(std::uint64_t(std::int64_t(std::int32_t(operand.displacement))), 64);
    if (operand.reg < 16) address = g.binary(lp::Op::Add, c.value(register_place(operand.reg)), address);
    if (operand.index != Operand::kNoIndex)
      address = g.binary(lp::Op::Add, address,
          g.binary(lp::Op::Shl, c.value(register_place(operand.index)), g.constant(operand.scale_shift, 8)));
    return address;
  };
  const auto read = [&](const Operand& operand, unsigned bytes) {
    if (operand.immediate) return g.constant(operand.immediate_value, bytes * 8);
    if (operand.memory) return c.load(address_of(operand), bytes * 8);
    return read_register(operand.reg, bytes, operand.high_byte);
  };
  const auto write = [&](const Operand& operand, unsigned bytes, lp::Ref value) {
    if (operand.memory) c.store(address_of(operand), value, bytes * 8);
    else write_register(operand.reg, bytes, operand.high_byte, value);
  };
  const auto set_all_flags = [&](Producer::Kind kind, lp::Ref left, lp::Ref right, lp::Ref result) {
    status = carry = Producer{kind, left, right, result, ++serial};
    c.assign(kStatusFlags, g.opaque(kFlagsOf + unsigned(kind), 8, left, right));
    c.assign(kCarryFlag, g.opaque(kFlagsOf + 16 + unsigned(kind), 1, left, right));
  };
  // The branch condition over the operands of whatever set the flags it reads.
  const auto condition = [&](unsigned code) {
    const auto unknown = [&] { return g.opaque(kConditionOf + code, 1, c.value(kStatusFlags), c.value(kCarryFlag)); };
    const auto zero = [&](lp::Ref value) { return g.compare(lp::Op::Eq, value, g.constant(0, g.bits(value))); };
    const auto sign = [&](lp::Ref value) { return g.extract(value, g.bits(value) - 1, 1); };
    const bool together = status.serial == carry.serial;
    lp::Ref test = lp::kNone;
    switch (code & 14U) {
      case 2:  // below: carry
        test = carry.kind == Producer::Sub ? g.compare(lp::Op::Ult, carry.left, carry.right)
            : carry.kind == Producer::Add ? g.compare(lp::Op::Ult, carry.result, carry.left)
            : carry.kind == Producer::Logic ? g.constant(0, 1) : unknown();
        break;
      case 4:  // equal: zero
        test = status.kind == Producer::Sub ? g.compare(lp::Op::Eq, status.left, status.right)
            : status.kind != Producer::None ? zero(status.result) : unknown();
        break;
      case 6:  // below or equal: carry or zero
        test = together && status.kind == Producer::Sub ? g.invert(g.compare(lp::Op::Ult, status.right, status.left))
            : together && status.kind == Producer::Logic ? zero(status.result) : unknown();
        break;
      case 8:  // sign
        test = status.kind != Producer::None ? sign(status.result) : unknown();
        break;
      case 12:  // less: sign differs from overflow
        test = status.kind == Producer::Sub ? g.compare(lp::Op::Slt, status.left, status.right)
            : status.kind == Producer::Logic ? sign(status.result) : unknown();
        break;
      case 14:  // less or equal
        test = status.kind == Producer::Sub ? g.invert(g.compare(lp::Op::Slt, status.right, status.left))
            : status.kind == Producer::Logic
                ? g.invert(g.compare(lp::Op::Slt, g.constant(0, g.bits(status.result)), status.result))
                : unknown();
        break;
      default: test = unknown();
    }
    return (code & 1U) ? g.invert(test) : test;
  };

  for (unsigned i = 0; i < count && c.complete(); ++i) {
    const auto& op = instructions[i];
    const unsigned bytes = op.width, bits = bytes * 8;
    c.work(1);
    // PUSH/POP/CALL/RET also move RSP, which these laws do not describe.
    if (op.stack_adjust) { c.barrier(); continue; }
    switch (op.kind) {
      case Instruction::Nop: break;
      case Instruction::Move: case Instruction::MoveByte: write(op.lhs, bytes, read(op.rhs, bytes)); break;
      case Instruction::MoveZeroExtend:
        write_register(op.lhs.reg, 8, false, g.extend(lp::Op::ZeroExtend, read(op.rhs, bytes), 64));
        break;
      case Instruction::MoveSignExtend: {
        const unsigned source = op.opcode == 0x63 ? 4U : (op.opcode & 1U) ? 2U : 1U;
        write_register(op.lhs.reg, bytes, false, g.extend(lp::Op::SignExtend, read(op.rhs, source), bits));
        break;
      }
      case Instruction::Lea: {
        const auto address = address_of(op.rhs);
        if (address == lp::kNone || bytes < 4) c.barrier();
        else write_register(op.lhs.reg, bytes, false, bytes == 8 ? address : g.extract(address, 0, 32));
        break;
      }
      case Instruction::Add: case Instruction::Subtract: case Instruction::And: case Instruction::Or:
      case Instruction::Xor: case Instruction::Compare: case Instruction::Test: {
        const auto left = read(op.lhs, bytes), right = read(op.rhs, bytes);
        const bool subtracts = op.kind == Instruction::Subtract || op.kind == Instruction::Compare;
        const auto how = op.kind == Instruction::Add ? lp::Op::Add : subtracts ? lp::Op::Sub
            : op.kind == Instruction::Or ? lp::Op::Or : op.kind == Instruction::Xor ? lp::Op::Xor : lp::Op::And;
        const auto result = g.binary(how, left, right);
        if (op.kind != Instruction::Compare && op.kind != Instruction::Test) write(op.lhs, bytes, result);
        set_all_flags(op.kind == Instruction::Add ? Producer::Add : subtracts ? Producer::Sub : Producer::Logic,
                      left, right, result);
        break;
      }
      case Instruction::Increment: case Instruction::Decrement: {
        // Every flag but the carry, exactly as ADD or SUB of one would set them.
        const auto left = read(op.lhs, bytes), one = g.constant(1, bits);
        const bool down = op.kind == Instruction::Decrement;
        const auto result = g.binary(down ? lp::Op::Sub : lp::Op::Add, left, one);
        write(op.lhs, bytes, result);
        status = Producer{down ? Producer::Sub : Producer::Add, left, one, result, ++serial};
        c.assign(kStatusFlags, g.opaque(kFlagsOf + 32 + unsigned(down), 8, left));
        break;
      }
      case Instruction::ShiftLeft: case Instruction::ShiftRight: case Instruction::ShiftArithmetic:
      case Instruction::RotateLeft: case Instruction::RotateRight: {
        if (op.lhs.memory) { c.barrier(); break; }
        const bool rotate = Instruction::rotate(op.kind);
        const unsigned limit = bytes == 8 ? 63 : 31;
        const auto amount = op.rhs.immediate ? g.constant(op.rhs.immediate_value & limit, 8)
            : g.binary(lp::Op::And, g.extract(c.value(register_place(op.rhs.reg)), 0, 8), g.constant(limit, 8));
        const auto how = op.kind == Instruction::ShiftLeft ? lp::Op::Shl : op.kind == Instruction::ShiftRight ? lp::Op::Shr
            : op.kind == Instruction::ShiftArithmetic ? lp::Op::Sar : op.kind == Instruction::RotateLeft ? lp::Op::Rol : lp::Op::Ror;
        const auto left = read(op.lhs, bytes);
        const auto result = g.binary(how, left, amount);
        write(op.lhs, bytes, result);
        if (g.is_const(amount) && g[amount].imm == 0) break;  // a count of zero changes no flag
        // What these leave in the flags depends on the count and, for some
        // flags, on what was there: stated as such, and settled by the
        // processor in the round it executes. A shift by a literal still
        // defines zero and sign from its result.
        const bool literal = g.is_const(amount);
        c.assign(kCarryFlag, literal ? g.opaque(kFlagsOf + 48 + unsigned(op.kind), 1, left, amount)
                                     : g.opaque(kFlagsOf + 48 + unsigned(op.kind), 1, left, amount, c.value(kCarryFlag)));
        c.assign(kStatusFlags, g.opaque(kFlagsOf + 80 + unsigned(op.kind), 8, left, amount, c.value(kStatusFlags)));
        // A rotation also rewrites the overflow flag, so nothing that set the
        // flags before it can speak for them any more.
        carry = Producer{};
        carry.serial = ++serial;
        status = !rotate && literal ? Producer{Producer::Result, lp::kNone, lp::kNone, result, serial} : Producer{};
        if (status.kind == Producer::None) status.serial = ++serial;
        break;
      }
      case Instruction::SignedMultiply: {
        const auto left = op.opcode == 0x0faf ? read(op.lhs, bytes) : read(op.rhs, bytes);
        const auto right = op.opcode == 0x0faf ? read(op.rhs, bytes) : g.constant(op.multiplier, bits);
        write_register(op.lhs.reg, bytes, false, g.binary(lp::Op::Mul, left, right));
        status = carry = Producer{};
        c.assign(kStatusFlags, g.opaque(kFlagsOf + 120, 8, left, right, c.value(kStatusFlags)));
        c.assign(kCarryFlag, g.opaque(kFlagsOf + 121, 1, left, right));
        break;
      }
      case Instruction::ConditionalMove: {
        const auto moved = g.select(condition(op.opcode & 15U), read(op.rhs, bytes), read(op.lhs, bytes));
        write_register(op.lhs.reg, bytes, false, moved);
        break;
      }
      case Instruction::Conditional: c.branch(condition(op.opcode & 15U)); break;
      case Instruction::Jump: c.branch(g.constant(1, 1)); break;
      default: c.barrier();
    }
  }
  return c.finish();
}
// Independent questions about the dataflow of one complete loop. They can
// overlap (e.g. a linked-list search). No resolution or guest read is needed.
enum MemoryFamily : unsigned { AccumulatorOrList = 1U, DataExit = 2U, ReadOperateWrite = 4U };
inline unsigned memory_family_mask(const lp::Law& law) {
  if (!law.complete || law.graph.exhausted() || law.loads.empty() || law.taken == lp::kNone) return 0;
  struct Dependencies {
    unsigned registers = 0;
    bool loaded = false;
  };
  std::vector<Dependencies> dependencies(law.graph.size());
  unsigned address_registers = 0;
  for (lp::Ref i = 0; i < law.graph.size(); ++i) {
    const auto& node = law.graph[i];
    auto& info = dependencies[i];
    if (node.op == lp::Op::Input) {
      const auto place = lp::Place::from_key(node.imm);
      if (place.space == lp::Space::Register && place.index < 16) info.registers = 1U << place.index;
    } else if (node.op == lp::Op::Load) {
      // A pointer used to address a load is not an arithmetic operand of
      // its value. A pointer loaded for another access is list traversal.
      address_registers |= dependencies[node.a].registers;
      info.loaded = true;
    } else {
      for (auto child : {node.a, node.b, node.c}) {
        if (child == lp::kNone) continue;
        info.registers |= dependencies[child].registers;
        info.loaded |= dependencies[child].loaded;
      }
    }
  }
  unsigned mask = dependencies[law.taken].loaded ? DataExit : 0U;
  for (const auto ref : law.loads)
    if (dependencies[law.graph[ref].a].loaded) mask |= AccumulatorOrList;
  for (const auto& store : law.stores) {
    address_registers |= dependencies[store.address].registers;
    if (dependencies[store.address].loaded) mask |= AccumulatorOrList;
    // A direct copy carries the load itself. A new value derived from
    // loaded data is the read/operate/write family.
    if (dependencies[store.value].loaded && law.graph[store.value].op != lp::Op::Load) mask |= ReadOperateWrite;
  }
  for (const auto& assignment : law.assigns) {
    if (assignment.place.space != lp::Space::Register || assignment.place.index >= 16) continue;
    const auto bit = 1U << assignment.place.index;
    auto update = assignment.value;
    // Keeping the untouched high bits of a partial-register destination
    // is not an accumulator. Inspect the low result in that common case.
    const auto& node = law.graph[update];
    if (node.op == lp::Op::Concat && law.graph[node.a].op == lp::Op::Extract) {
      const auto& high = law.graph[node.a];
      const auto& source = law.graph[high.a];
      if (source.op == lp::Op::Input && source.imm == assignment.place.key() &&
          high.imm == law.graph[node.b].bits) update = node.b;
    }
    const auto& value = dependencies[update];
    if (value.loaded && ((address_registers | value.registers) & bit)) mask |= AccumulatorOrList;
  }
  return mask;
}
// The law of one decoded block.
inline lp::Law block_law(const Block& block, lp::Graph::Budget budget = {}) {
  return sequence_law(block.instructions.data(), block.count, block.long_mode, budget);
}

// A whole loop as Ether decodes it. Ether cuts its blocks where translating
// them is convenient (after a multiplication, before a DEC that follows a
// carry, at four stores); the instructions are the same either way, so the
// loop is the blocks one after another and its law is the law of that run.
// A caller able to bound the grant can also compose the straight path
// through an interior conditional. All other clients still require one exit.
struct EarlyExit {
  unsigned branch = 0, counter = 0, bound = 0;
  std::uint64_t stride = 0;
  bool descending = false, inclusive = false;
  unsigned limit(const std::uint64_t* regs, unsigned grant) const noexcept {
    if (!stride) return grant;
    // Compare before subtracting. Never project through a wrap, including
    // the canonical last round. Leave the first uncertain round to x86.
    const auto low = regs[descending ? bound : counter];
    const auto high = regs[descending ? counter : bound];
    if (high <= low) return 0;
    return unsigned(std::min<std::uint64_t>(grant, (high - low - !inclusive) / stride));
  }
};
struct Loop {
  static constexpr unsigned kMaxInstructions = 32;
  std::array<Instruction, kMaxInstructions> instructions{};
  unsigned count = 0, blocks = 0;
  bool whole = false, register_only = true;
};
// Prove a monotonically updated unsigned 64-bit counter compared to
// an invariant register. No implicit writers, value guesses or RIP list.
inline bool prove_early_exit(const Loop& loop, unsigned at, EarlyExit& out) noexcept {
  if (at < 2 || at + 1 >= loop.count) return false;
  const auto& cmp = loop.instructions[at - 1];
  const unsigned cc = loop.instructions[at].opcode & 15U;
  if (cmp.kind != Instruction::Compare || cmp.width != 8 || cmp.lhs.memory ||
      cmp.rhs.memory || cmp.lhs.immediate || cmp.rhs.immediate ||
      cmp.lhs.reg >= 16 || cmp.rhs.reg >= 16 || cmp.lhs.reg == cmp.rhs.reg ||
      (cc != 2 && cc != 3 && cc != 6 && cc != 7)) return false;
  EarlyExit proof{at, cmp.lhs.reg, cmp.rhs.reg, 0, cc == 2 || cc == 6, cc == 2 || cc == 7};
  for (unsigned i = 0; i < loop.count; ++i) {
    const auto& op = loop.instructions[i];
    if (op.stack_adjust) return false;
    switch (op.kind) {
      case Instruction::Nop: case Instruction::Compare: case Instruction::Test:
      case Instruction::Conditional: case Instruction::Jump: continue;
      case Instruction::Move: case Instruction::Lea: case Instruction::Add:
      case Instruction::Subtract: case Instruction::Increment: case Instruction::Decrement:
        if (op.lhs.memory) continue;
        if (op.lhs.high_byte || op.lhs.reg == proof.bound) return false;
        if (op.lhs.reg != proof.counter) continue;
        if (proof.stride || i >= at - 1 || op.width != 8) return false;
        if (op.kind == (proof.descending ? Instruction::Decrement : Instruction::Increment))
          proof.stride = 1;
        else if (op.kind == (proof.descending ? Instruction::Subtract : Instruction::Add) &&
                 op.rhs.immediate && op.rhs.immediate_value > 0 && op.rhs.immediate_value <= 0x7fffffffU)
          proof.stride = op.rhs.immediate_value;
        else return false;
        break;
      default: return false;
    }
  }
  if (!proof.stride) return false;
  out = proof;
  return true;
}

inline Loop decode_loop(const std::uint8_t* code, unsigned length, std::uint64_t rip,
                        EarlyExit* guard = nullptr) {
  Loop loop;
  unsigned interior = Loop::kMaxInstructions;
  if (guard) *guard = {};
  for (unsigned at = 0; at < length;) {
    const auto block = ether_arm64::decode(code + at, length - at, rip + at, true);
    if (!block.count || !block.size || loop.count + block.count > Loop::kMaxInstructions) return loop;
    for (unsigned i = 0; i < block.count; ++i) {
      const auto& op = block.instructions[i];
      const bool branch = op.kind == Instruction::Conditional || op.kind == Instruction::Jump;
      const bool last = at + block.size == length && i + 1 == block.count;
      if (last && (!branch || block.target != rip)) return loop;
      if (branch && !last) {
        if (!guard || op.kind != Instruction::Conditional || interior != Loop::kMaxInstructions)
          return loop;
        interior = loop.count;
      }
      loop.instructions[loop.count++] = op;
    }
    loop.register_only = loop.register_only && block.register_only;
    ++loop.blocks;
    at += block.size;
  }
  if (interior != Loop::kMaxInstructions && !prove_early_exit(loop, interior, *guard)) return loop;
  loop.whole = loop.count >= 2;
  return loop;
}
inline lp::Law loop_law(const Loop& loop, lp::Graph::Budget budget = {}) {
  return sequence_law(loop.instructions.data(), loop.count, true, budget);
}

// A register is where the law keeps its value: read from one array, write to another.
template <class Registers>
unsigned resolve_registers(const lp::Plan& plan, const std::uint64_t* now, Registers& after, unsigned limit,
                           unsigned minimum, lp::Plan::Decline* why = nullptr, unsigned canonical_cost = 1,
                           unsigned* short_exit_rounds = nullptr) {
  return plan.resolve(
      [now](lp::Place place, std::uint64_t& value) {
        if (place.space != lp::Space::Register || place.index >= 16) return false;
        value = now[place.index];
        return true;
      },
      [&after](lp::Place place, std::uint64_t value) { after[place.index] = value; }, limit, minimum, why,
      canonical_cost, short_exit_rounds);
}
// The same, for a law that also reads and stores memory: `memory` is the processor answering for its own.
template <class Registers, class Memory>
unsigned resolve_registers_and_memory(const lp::Plan& plan, const std::uint64_t* now, Registers& after,
                                      Memory&& memory, unsigned limit, unsigned minimum, lp::Plan::Decline* why,
                                      unsigned canonical_cost, unsigned* short_exit_rounds = nullptr) {
  return plan.resolve(
      [now](lp::Place place, std::uint64_t& value) {
        if (place.space != lp::Space::Register || place.index >= 16) return false;
        value = now[place.index];
        return true;
      },
      [&after](lp::Place place, std::uint64_t value) { after[place.index] = value; }, memory, limit, minimum, why,
      canonical_cost, short_exit_rounds);
}
}  // namespace cosmic_pc::ether_laws
