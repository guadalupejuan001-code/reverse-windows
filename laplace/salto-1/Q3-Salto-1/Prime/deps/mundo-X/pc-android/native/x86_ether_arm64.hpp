#pragma once

#include "x86_retirement_family.hpp"
#include "x86_quantum_alu.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#ifndef MUNDO_X_ETHER_UNIFIED_READ_PROBE
#define MUNDO_X_ETHER_UNIFIED_READ_PROBE 1
#endif
static_assert(MUNDO_X_ETHER_UNIFIED_READ_PROBE == 0 || MUNDO_X_ETHER_UNIFIED_READ_PROBE == 1,
              "Unified JIT read probe must be 0 or 1");

#if defined(__aarch64__) && defined(__linux__) && \
    defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define MUNDO_X_ETHER_ARM64_BLOCKS 1
#include <sys/mman.h>
#include <sys/syscall.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#endif

namespace cosmic_pc::ether_arm64 {

struct GenerationBucket {
  std::uint64_t generations = 0, dispatches = 0, guest_steps = 0, code_bytes = 0, compile_ns = 0;
  void add(const GenerationBucket& other) noexcept {
    generations += other.generations;
    dispatches += other.dispatches;
    guest_steps += other.guest_steps;
    code_bytes += other.code_bytes;
    compile_ns += other.compile_ns;
  }
};

struct GenerationHistogram {
  // One observation per published native translation (including recompilations).
  // Bins count committed block dispatches: 0, 1, 2–9, 10–99, 100–999, 1000+.
  std::array<GenerationBucket, 6> bins{}, joint_bins{};
  std::uint64_t joint_generations = 0, joint_compile_ns = 0;
  void record(std::uint64_t uses, std::uint64_t steps, std::uint64_t bytes, std::uint64_t ns,
              bool joint = false) noexcept {
    const unsigned bin = uses == 0 ? 0 : uses == 1 ? 1 : uses < 10 ? 2 :
                         uses < 100 ? 3 : uses < 1000 ? 4 : 5;
    const GenerationBucket observation{1, uses, steps, bytes, ns};
    bins[bin].add(observation);
    if (joint) joint_bins[bin].add(observation);
  }
  void add(const GenerationHistogram& other) noexcept {
    for (unsigned i = 0; i < bins.size(); ++i) {
      bins[i].add(other.bins[i]);
      joint_bins[i].add(other.joint_bins[i]);
    }
    joint_generations += other.joint_generations;
    joint_compile_ns += other.joint_compile_ns;
  }
};

// The execution budget counts retired guest steps, one active cycle per step
// in Cpu::clock_cycles(). It is independent of the x86 timestamp counter.
inline constexpr std::uint64_t kExecutionTargetHz = 4'500'000'000'000ULL;

// 32,768 translated blocks. Sets, admission probes and native mappings stay
// allocated on demand; increasing this ceiling does not preallocate every entry.
inline constexpr unsigned kTranslationCacheSets = 8192;
inline constexpr unsigned kTranslationCacheWays = 4;

inline constexpr std::size_t translation_cache_set_index(
    std::uint64_t rip, std::uint64_t logical_bytes) noexcept {
  // Fold in the rest of a canonical guest address before mixing instruction
  // offsets. Otherwise two code regions 32 MiB apart occupy the same sets.
  const auto offset = rip & (logical_bytes - 1);
  const auto folded = offset ^ (offset >> 25) ^ (offset >> 38);
  return (folded ^ (folded >> 5) ^ (folded >> 12)) & (kTranslationCacheSets - 1);
}

inline constexpr unsigned kStackAccess = 16; // Packed alongside the RAM callback's width.
inline constexpr unsigned kMemoryAluAccess = 32;
inline constexpr unsigned kSubtractAccess = 64;

// Decode only the register and ordinary-memory forms the ARM64 backend
// implements. The interpreter owns all other prefixes, operands and opcodes.
struct Operand {
  static constexpr unsigned kNoIndex = 16, kRipBase = 17;
  unsigned reg = 0;
  std::uint32_t displacement = 0;
  std::uint64_t immediate_value = 0;
  unsigned index = kNoIndex, scale_shift = 0;
  bool memory = false, immediate = false, stack = false, high_byte = false;

  std::uint8_t segment_prefix = 0;

  static Operand literal(std::uint64_t value) noexcept {
    Operand operand;
    operand.immediate = true;
    operand.immediate_value = value;
    return operand;
  }
};

struct Instruction {
  enum Kind {
    Unsupported, Move, MoveByte, MoveZeroExtend, MoveSignExtend, Lea, Nop, Compare, Test, Increment, Decrement,
    Add, Subtract, And, Or, Xor, ShiftLeft, ShiftRight, ShiftArithmetic,
    RotateLeft, RotateRight, SignedMultiply, ConditionalMove, Conditional, Jump,
    // Near CALL rel32 (stores the return address at [RSP-8]) and RET (loads it).
    Call, Return,
    // Translator-only forms (decode_jit): NOT r and NEG r (F7 /2, /3, 32/64-bit
    // registers) and SETcc r8 (0F 90-9F), which ends its block and is completed
    // after the x86 flags are committed, like CMOVcc. NEG's flags are those of
    // SUB 0,r, recorded through the Subtract machinery with left = 0.
    Not, Negate, SetCondition, BitScan
  };
  Kind kind = Move;
  Operand lhs, rhs;
  std::uint64_t multiplier = 0;
  unsigned width = 0, begin = 0, end = 0, opcode = 0, condition = 0;
  // PUSH, POP, CALL and RET move RSP by this much after their memory access.
  // The access itself uses RSP as it was (PUSH writes [RSP-8], POP reads [RSP]).
  int stack_adjust = 0;

  static bool logical(Kind kind) noexcept {
    return kind == Test || kind == And || kind == Or || kind == Xor;
  }
  static bool shift(Kind kind) noexcept {
    return kind == ShiftLeft || kind == ShiftRight || kind == ShiftArithmetic;
  }
  static bool rotate(Kind kind) noexcept {
    return kind == RotateLeft || kind == RotateRight;
  }
  static bool sets_auxiliary(Kind kind) noexcept {
    return kind == Add || kind == Subtract || kind == Compare ||
        kind == Increment || kind == Decrement || kind == Negate;
  }
  bool definitely_writes_flags() const noexcept {
    if (sets_auxiliary(kind) || logical(kind) || kind == SignedMultiply) return true;
    if (!shift(kind) && !rotate(kind)) return false;
    return rhs.immediate && (rhs.immediate_value & (width == 8 ? 63u : 31u));
  }
  bool writes_ram() const noexcept {
    return lhs.memory && (kind == Move || kind == MoveByte || kind == Add || kind == Subtract || kind == Call);
  }
  bool writes_esp_dword() const noexcept {
    return opcode == 0x89 && width == 4 && lhs.memory && lhs.stack &&
        lhs.reg == 4 && lhs.index == Operand::kNoIndex;
  }
  bool writes_register() const noexcept {
    return !lhs.memory && kind != Nop && kind != Compare && kind != Test &&
        kind != Conditional && kind != Jump && kind != Call && kind != Return;
  }
  // A transfer that ends the block with a known (CALL, JMP) or loaded (RET) target.
  bool transfers() const noexcept {
    return kind == Conditional || kind == Jump || kind == Call || kind == Return;
  }
};

inline constexpr retirement::Family instruction_family(Instruction::Kind kind, unsigned opcode = 0) noexcept {
  using I=Instruction;
  using F=retirement::Family;
  switch (kind) {
    case I::Move: case I::MoveByte: case I::MoveZeroExtend: case I::MoveSignExtend:
    case I::Lea: return F::Registers;
    case I::Nop: return opcode == 0x0f18 ? F::Cache : F::Registers;
    case I::Add: case I::Subtract: case I::Increment: case I::Decrement:
    case I::Compare: case I::SignedMultiply: return F::Arithmetic;
    case I::Test: case I::And: case I::Or: case I::Xor: return F::Logic;
    case I::ShiftLeft: case I::ShiftRight: case I::ShiftArithmetic:
    case I::RotateLeft: case I::RotateRight: case I::BitScan: return F::Bits;
    case I::ConditionalMove: case I::Conditional: case I::Jump: case I::Call: case I::Return: return F::Control;
    case I::Negate: return F::Arithmetic;
    case I::Not: return F::Logic;
    case I::SetCondition: return F::Control;
    case I::Unsupported: return F::Unknown;
  }
  return F::Unknown;
}

struct Block {
  static constexpr unsigned kMaxBytes = 64, kMaxInstructions = 16;
  static constexpr unsigned kMaxWrites = 4;
  static constexpr unsigned kNoFlagSource = kMaxInstructions;
  std::array<Instruction, kMaxInstructions> instructions{};
  unsigned count = 0, size = 0, flag_width = 0, flag_index = 0, writes = 0, ram_adds = 0;
  unsigned auxiliary_index = kNoFlagSource, rotate_carry_index = kNoFlagSource;
  unsigned decrement_carry_index = kNoFlagSource;
  unsigned rotate_overflow_index = kNoFlagSource, rotates = 0;
  unsigned variable_rotates = 0;
  unsigned last_wide_rotate_offset = kMaxBytes, last_variable_rotate_offset = kMaxBytes;
  Instruction::Kind flag_op = Instruction::Move;
  std::uint64_t target = 0;
  bool long_mode = true, repeats = false, register_only = true, reads_segment = false;
  bool rejected = false;
  // Ends before an instruction outside the translated subset. See decode_jit().
  bool prefix = false;

  enum class BranchFusion { None, TestZero, CompareImmediate };

  BranchFusion branch_fusion() const noexcept {
    if (count < 2 || flag_index != count - 2 ||
        rotate_carry_index != kNoFlagSource) return BranchFusion::None;
    const auto& producer = instructions[count - 2];
    const auto& branch = instructions[count - 1];
    if (branch.kind != Instruction::Conditional || producer.end != branch.begin ||
        producer.lhs.memory || producer.lhs.immediate || producer.lhs.high_byte ||
        producer.rhs.memory || producer.rhs.high_byte) return BranchFusion::None;
    if (producer.kind == Instruction::Test && !producer.rhs.immediate &&
        producer.lhs.reg == producer.rhs.reg && (branch.opcode & 14U) == 4U)
      return BranchFusion::TestZero;
    if (producer.kind == Instruction::Compare && producer.rhs.immediate && branch.condition < 16)
      return BranchFusion::CompareImmediate;
    return BranchFusion::None;
  }

  bool ends_in_back_edge(std::uint64_t start) const noexcept {
    if (!count) return false;
    const auto& last = instructions[count - 1];
    return (last.kind == Instruction::Conditional || last.kind == Instruction::Jump) &&
           target <= start + last.begin;
  }

  bool chainable() const noexcept {
    if (!can_translate() || !register_only || repeats) return false;
    const auto kind = instructions[count - 1].kind;
    if (kind == Instruction::Conditional || kind == Instruction::Jump) return true;
    // A limit on the translator can cut straight-line code without a guest
    // control transfer. Keep explicit exits on their existing paths.
    return (count == kMaxInstructions || size == kMaxBytes) &&
        kind != Instruction::ConditionalMove && kind != Instruction::SignedMultiply &&
        kind != Instruction::SetCondition && kind != Instruction::BitScan;
  }

  // A long-mode block with memory operands that may also link into a native
  // chain, on the serialized processor path only (the dispatcher checks it).
  // The chain guard retires it exactly as the dispatcher does: a failed RAM
  // guard ends the chain before this block, staged stores are published before
  // its successor runs, and a CALL or RET is retired like any other exit.
  bool memory_chainable() const noexcept {
    if (!can_translate() || register_only || repeats || prefix || !long_mode) return false;
    const auto kind = instructions[count - 1].kind;
    if (kind == Instruction::Conditional || kind == Instruction::Jump ||
        kind == Instruction::Call || kind == Instruction::Return) return true;
    return (count == kMaxInstructions || size == kMaxBytes || writes == kMaxWrites) &&
        kind != Instruction::ConditionalMove && kind != Instruction::SignedMultiply &&
        kind != Instruction::SetCondition && kind != Instruction::BitScan;
  }
  // Either kind of chain link; see chainable() and memory_chainable().
  bool links() const noexcept { return chainable() || memory_chainable(); }

  // A single interpreted instruction costs less than replacing a warm block
  // and setting up an executable mapping for the same amount of guest work.
  // Measured again for lone control transfers (Linux on ARM64, Dec 2026): 22 %
  // fewer interpreted steps, but more compiles made the boot 20 % slower.
  bool can_translate() const noexcept { return !rejected && count > 1; }

  bool stages_ram() const noexcept {
    return writes && (writes > 1 || !instructions[count - 1].writes_ram());
  }

  bool uses_add_rotate_zero_condition() const noexcept {
    if (flag_op != Instruction::Add || !long_mode || writes || register_only || !count ||
        flag_width != 8 || rotate_carry_index == kNoFlagSource) return false;
    const auto& last = instructions[count - 1];
    // ROL/ROR leave ZF unchanged, so equality tests still observe the ADD.
    return last.kind == Instruction::Conditional && (last.opcode & 0x0eU) == 4;
  }

  bool uses_arm_condition() const noexcept {
    if (!count || !flag_width) return false;
    if (rotate_carry_index != kNoFlagSource) return uses_add_rotate_zero_condition();
    const auto& last = instructions[count - 1];
    if (last.kind != Instruction::Conditional || last.condition >= 16) return false;
    const auto condition = last.opcode & 15;
    if (Instruction::logical(flag_op)) return condition == 4 || condition == 5;
    return flag_op == Instruction::Compare || (flag_width >= 4 &&
        (flag_op == Instruction::Subtract || (flag_op == Instruction::Decrement && condition == 5)));
  }
};

#include "x86_laplace_substitution.hpp"
#include "x86_laplace_boolean.hpp"
#include "x86_reversible_loop.hpp"
#include "x86_laplace_terminal.hpp"

inline bool fixed_loop_addresses(const Block& block) noexcept {
  unsigned fixed = 0xffffU;
  for (unsigned i = 0; i < block.count; ++i) {
    const auto& op = block.instructions[i];
    if (op.writes_register()) fixed &= ~(1U << op.lhs.reg);
    if (op.stack_adjust) fixed &= ~(1U << 4);  // PUSH/POP/CALL/RET move RSP
  }
  const auto fixed_register = [&](unsigned reg) {
    return reg >= Operand::kNoIndex || (fixed & (1U << reg)) != 0;
  };
  const auto fixed_address = [&](const Operand& operand) {
    return !operand.memory || (fixed_register(operand.reg) && fixed_register(operand.index));
  };
  for (unsigned i = 0; i < block.count; ++i) {
    const auto& op = block.instructions[i];
    if (!fixed_address(op.lhs) || (op.kind != Instruction::Lea && !fixed_address(op.rhs)))
      return false;
    if (op.writes_register()) {
      const auto bit = 1U << op.lhs.reg;
      // A full-width move from an invariant input overwrites any
      // loop-carried value. A partial move still depends on the old register.
      if (op.kind == Instruction::Move && op.width >= 4 && !op.rhs.memory &&
          (op.rhs.immediate || fixed_register(op.rhs.reg)))
        fixed |= bit;
      else
        fixed &= ~bit;
    }
  }
  return true;
}

// x86 carry on subtraction is ARM's inverse carry. Parity conditions use
// the original interpreter, which also owns the final x86 flag calculation.
inline constexpr std::array<unsigned, 16> kArmCondition{
    6, 7, 3, 2, 0, 1, 9, 8, 4, 5, 16, 16, 11, 10, 13, 12};
inline constexpr std::array<Instruction::Kind, 8> kGroupOne{
    Instruction::Add, Instruction::Or, Instruction::Unsupported, Instruction::Unsupported,
    Instruction::And, Instruction::Subtract, Instruction::Xor, Instruction::Compare};

inline Block decode(const std::uint8_t* bytes, unsigned size, std::uint64_t rip, bool long_mode = true,
                    bool allow_segment_loads = false) {
  Block block;
  block.long_mode = long_mode;
  unsigned carry_boundary = 0;
  const auto sign_extend = [](std::uint32_t value, unsigned width) {
    return width == 1 && (value & 0x80) ? value | 0xffffff00U : value;
  };
  const auto signed_offset = [](std::uint32_t value) -> std::uint64_t {
    return (value >> 31) ? (0xffffffff00000000ULL | value) : value;
  };
  const auto canonical = [](std::uint64_t address) {
    return address >> 47 == 0 || address >> 47 == 0x1ffff;
  };
  bool fixed_stack_base = true;
  while (block.count < Block::kMaxInstructions && block.size < size) {
    unsigned pos = block.size;
    const unsigned begin = pos;
    unsigned opcode = bytes[pos++], rex = 0;
    // ENDBR64/ENDBR32 (F3 0F 1E FA/FB) are landing pads that do nothing without
    // CET: an ordinary no-op inside the block. A kernel built with IBT starts
    // every function with one, so as a boundary it split every call in two.
    if (opcode == 0xf3 && size - pos >= 3 && bytes[pos] == 0x0f && bytes[pos + 1] == 0x1e &&
        (bytes[pos + 2] == 0xfa || bytes[pos + 2] == 0xfb)) {
      Instruction endbr;
      endbr.begin = begin;
      endbr.opcode = 0x0f1e;
      endbr.kind = Instruction::Nop;
      endbr.end = pos + 3;
      block.instructions[block.count++] = endbr;
      block.size = endbr.end;
      continue;
    }
    // PAUSE, atomic instructions and fence/FX-state encodings are scalar
    // boundaries. Native work before the boundary is retired first.
    // This CPU exposes neither BMI1 nor ABM: as in the interpreter F3
    // before BSF/BSR is ignored. Leave all other F3 forms at the boundary.
    if (opcode == 0xf3 && long_mode && allow_segment_loads && pos < size) {
      const unsigned at = pos + ((bytes[pos] & 0xf0U) == 0x40U);
      if (size - at >= 3 && bytes[at] == 0x0f && (bytes[at + 1] & 0xfeU) == 0xbc)
        opcode = bytes[pos++];
    }
    if (opcode == 0xf3 || opcode == 0xf0) break;
    unsigned segment = 0;
    if (allow_segment_loads && long_mode && (opcode == 0x64 || opcode == 0x65)) {
      if (pos == size) break;
      segment = opcode;
      opcode = bytes[pos++];
    }
    const bool word = opcode == 0x66;
    if (word) {
      if (pos == size) break;
      opcode = bytes[pos++];
    }
    if (long_mode && opcode >= 0x40 && opcode <= 0x4f) {
      if (pos == size) break;
      rex = opcode;
      opcode = bytes[pos++];
    }
    // FS/GS-relative reads: MOV, and the ALU forms whose memory operand is the
    // source (ADD/OR/AND/SUB/XOR/CMP r, seg:[m]). read() adds the segment base;
    // Windows reaches its KPCR/TEB and Linux its per-CPU data this way.
    if (segment && opcode != 0x8b && opcode != 0x8a &&
        !(opcode <= 0x3b && (opcode & 7U) == 3U && kGroupOne[opcode >> 3] != Instruction::Unsupported)) break;
    if (opcode == 0xf0 || (opcode == 0x0f && pos < size && bytes[pos] == 0xae)) break;
    if (opcode == 0x0f && pos < size &&
        ((bytes[pos] & 0xfeU) == 0xb6U || (bytes[pos] & 0xfeU) == 0xbeU ||
         (bytes[pos] & 0xf0U) == 0x40U || bytes[pos] == 0xaf || bytes[pos] == 0x18 || bytes[pos] == 0x1f ||
         (allow_segment_loads && long_mode && (bytes[pos] & 0xfeU) == 0xbc) ||
         (allow_segment_loads && (bytes[pos] & 0xf0U) == 0x90U)))
      opcode = 0x0f00U | bytes[pos++];
    const auto form = opcode & 7;
    const auto direct_alu = opcode <= 0x3d && form <= 5
        ? kGroupOne[opcode >> 3] : Instruction::Unsupported;
    const bool binary_alu = direct_alu != Instruction::Unsupported && form < 4;
    const bool zero_extend = opcode == 0x0fb6 || opcode == 0x0fb7;
    const bool sign_extend_move = opcode == 0x0fbe || opcode == 0x0fbf ||
        (long_mode && opcode == 0x63 && (rex & 8));
    const bool move_byte = opcode == 0x88 || opcode == 0x8a;
    const bool conditional_move = (opcode & 0xfff0U) == 0x0f40U;
    const bool bit_scan = (opcode & 0xfffeU) == 0x0fbcU;
    const bool set_condition = (opcode & 0xfff0U) == 0x0f90U;  // only reached through decode_jit
    const bool group_immediate = opcode == 0x80 || opcode == 0x81 || opcode == 0x83;
    const bool move_immediate = opcode == 0xc6 || opcode == 0xc7;
    const bool test_immediate = opcode == 0xf6 || opcode == 0xf7;
    const bool multiply_immediate = opcode == 0x69 || opcode == 0x6b;
    const bool multiply = opcode == 0x0faf || multiply_immediate;
    const bool shift = opcode == 0xc1 || opcode == 0xd0 || opcode == 0xd1 || opcode == 0xd3;
    const bool carry_preserved = block.rotate_carry_index == Block::kNoFlagSource &&
        (!block.flag_width || block.flag_op == Instruction::Increment || block.flag_op == Instruction::Decrement);
    const auto immediate = [&](unsigned width, bool sign) {
      std::uint64_t value = 0;
      for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(bytes[pos++]) << (8 * i);
      if (sign && width < 8 && (value >> (8 * width - 1))) value |= UINT64_MAX << (8 * width);
      return Operand::literal(value);
    };
    Instruction op;
    op.begin = begin;
    op.opcode = opcode;
    op.width = (rex & 8) ? 8 : word ? 2 : 4;
    if (!long_mode && opcode >= 0x40 && opcode <= 0x4f) {
      op.lhs.reg = opcode & 7;
      op.kind = opcode < 0x48 ? Instruction::Increment : Instruction::Decrement;
    } else if (opcode >= 0xb0 && opcode <= 0xbf) {
      op.lhs.reg = (opcode & 7U) + ((rex & 1) ? 8 : 0);
      if (opcode < 0xb8) {
        if (!rex && op.lhs.reg >= 4) break;
        op.width = 1;
        op.kind = Instruction::MoveByte;
      }
      if (op.width > size - pos) break;
      op.rhs = immediate(op.width, false);
    } else if ((direct_alu != Instruction::Unsupported && form >= 4) || opcode == 0xa8 || opcode == 0xa9) {
      if (!(opcode & 1)) op.width = 1;
      const unsigned literal_width = op.width == 8 ? 4 : op.width;
      if (literal_width > size - pos) break;
      op.kind = direct_alu != Instruction::Unsupported ? direct_alu : Instruction::Test;
      op.rhs = immediate(literal_width, op.width == 8);
    } else if (opcode == 0x90 && !(rex & 1)) {
      op.kind = Instruction::Nop;
    } else if (opcode == 0x0f18 || opcode == 0x0f1f) {
      // PREFETCHh m8 and the long NOP are hints. The processor decodes their
      // operand and touches nothing: no read, no fault, no flag. A loop that
      // only walks a range to prefetch it is therefore a loop over registers.
      if (pos == size) break;
      const auto modrm = bytes[pos++];
      const auto mod = modrm >> 6;
      const auto rm = modrm & 7U, group = (modrm >> 3) & 7U;
      // The encodings the interpreter refuses stay with the interpreter.
      if (opcode == 0x0f18 ? (mod == 3 || group > 3) : group != 0) break;
      if (mod != 3) {
        unsigned base = rm;
        if (rm == 4) {
          if (pos == size) break;
          base = bytes[pos++] & 7U;
        }
        const unsigned disp_bytes = mod == 1 ? 1 : (mod == 2 || (mod == 0 && base == 5) ? 4 : 0);
        if (disp_bytes > size - pos) break;
        pos += disp_bytes;
      }
      op.kind = Instruction::Nop;
    } else if (opcode == 0x8b || opcode == 0x89 || opcode == 0x8d || opcode == 0x84 ||
        opcode == 0x85 || opcode == 0xff || zero_extend || sign_extend_move || move_byte || binary_alu ||
        group_immediate || move_immediate || test_immediate || shift || multiply || conditional_move ||
        set_condition || bit_scan) {
      if (pos == size) break;
      const auto modrm = bytes[pos++];
      const auto mod = modrm >> 6;
      const auto rm = modrm & 7U, group = (modrm >> 3) & 7U;
      const Operand reg{group + ((rex & 4) ? 8U : 0U)};
      Operand other{rm + ((rex & 1) ? 8U : 0U)};
      other.memory = mod != 3;
      if (segment && !other.memory) break;
      other.segment_prefix = static_cast<std::uint8_t>(segment);
      if (other.memory) {
        unsigned base = rm;
        if (rm == 4) {
          if (pos == size) break;
          const auto sib = bytes[pos++];
          base = sib & 7U;
          const auto index = (sib >> 3) & 7U;
          if (index != 4 || (rex & 2)) {
            other.index = index + ((rex & 2) ? 8U : 0U);
            other.scale_shift = sib >> 6;
          }
        }
        const bool no_base = mod == 0 && base == 5;
        if (no_base) other.reg = long_mode && rm == 5 ? Operand::kRipBase : Operand::kNoIndex;
        else other.reg = base + ((rex & 1) ? 8U : 0U);
        other.stack = !long_mode && !no_base && (base == 4 || base == 5);
        const unsigned disp_bytes = mod == 1 ? 1 : (mod == 2 || no_base ? 4 : 0);
        if (disp_bytes > size - pos) break;
        for (unsigned i = 0; i < disp_bytes; ++i)
          other.displacement |= std::uint32_t(bytes[pos++]) << (8 * i);
        other.displacement = sign_extend(other.displacement, disp_bytes);
      }
      const bool reg_first = opcode == 0x8b || opcode == 0x8d ||
          zero_extend || sign_extend_move || opcode == 0x8a || multiply || conditional_move || bit_scan ||
          (binary_alu && (opcode & 2));
      op.lhs = reg_first ? reg : other;
      op.rhs = reg_first ? other : reg;
      if (zero_extend || move_byte) {
        if (word && zero_extend) break;
        op.width = opcode == 0x0fb7 ? 2 : 1;
        // Without REX, byte register encodings 4 through 7 use the high byte.
        if (op.width == 1 && !rex && ((move_byte && reg.reg >= 4) ||
            (!other.memory && other.reg >= 4))) break;
        op.kind = move_byte ? Instruction::MoveByte : Instruction::MoveZeroExtend;
      } else if (sign_extend_move) {
        if (op.width < 4) break;
        if (opcode == 0x0fbe && !rex && !other.memory && other.reg >= 4) {
          op.rhs.reg -= 4;
          op.rhs.high_byte = true;
        }
        op.kind = Instruction::MoveSignExtend;
      } else if (conditional_move) {
        // Memory sources must be evaluated even when the condition is false.
        if (other.memory || op.width < 4) break;
        op.kind = Instruction::ConditionalMove;
      } else if (bit_scan) {
        if (word || op.width < 4) break;
        op.kind = Instruction::BitScan;  // partial flags, committed at block end
      } else if (set_condition) {
        // SETcc r8 in a low byte register (AH-BH stay with the interpreter).
        if (other.memory || word || (!rex && other.reg >= 4)) break;
        op.lhs = other;
        op.rhs = {};
        op.width = 1;
        op.condition = opcode & 15U;
        op.kind = Instruction::SetCondition;
      } else if (test_immediate && allow_segment_loads && opcode == 0xf7 && (group == 2 || group == 3)) {
        // NOT r32/r64 changes no flag; NEG sets them as SUB 0,r.
        if (other.memory || op.width < 4) break;
        op.lhs = other;
        op.rhs = {};
        op.kind = group == 2 ? Instruction::Not : Instruction::Negate;
      } else if (opcode == 0x8d) {
        if (!other.memory) break;
        op.kind = Instruction::Lea;
      } else if (opcode == 0xff) {
        if (other.memory || group > 1) break;
        op.kind = group == 0 ? Instruction::Increment : Instruction::Decrement;
      } else if (group_immediate || move_immediate || test_immediate) {
        if (group_immediate) {
          op.kind = kGroupOne[group];
          if (op.kind == Instruction::Unsupported || (other.memory && op.kind != Instruction::Compare)) break;
        } else {
          if (group != 0) break;
          op.kind = test_immediate ? Instruction::Test
              : opcode == 0xc6 ? Instruction::MoveByte : Instruction::Move;
        }
        if (opcode == 0x80 || opcode == 0xc6 || opcode == 0xf6) {
          op.width = 1;
          if (!rex && !other.memory && other.reg >= 4) break;
        }
        const unsigned literal_width = opcode == 0x83 ? 1 : (op.width == 8 ? 4 : op.width);
        if (literal_width > size - pos) break;
        op.rhs = immediate(literal_width, opcode == 0x83 || op.width == 8);
      } else if (multiply) {
        // IMUL changes CF and OF while preserving the other arithmetic flags.
        if (op.width < 4 || block.flag_width) break;
        op.kind = Instruction::SignedMultiply;
        if (multiply_immediate) {
          const unsigned literal_width = opcode == 0x6b ? 1 : 4;
          if (literal_width > size - pos) break;
          op.multiplier = immediate(literal_width, true).immediate_value;
        }
      } else if (shift) {
        // D0 /5 shifts one low byte, preserves its register's upper bits,
        // and consumes the same incoming AF as the scalar SHR implementation.
        const bool byte_shr = opcode == 0xd0;
        if (byte_shr) {
          if (!long_mode || group != 5 || (!rex && other.reg >= 4)) break;
          op.width = 1;
        }
        if (other.memory || (!byte_shr && op.width < 4)) break;
        if (opcode == 0xc1 && pos == size) break;
        if (group <= 1) {
          // A runtime zero count inherits CF and OF. Keep any earlier
          // outstanding rotate flags in the preceding block.
          if (opcode == 0xd3 && block.rotate_carry_index != Block::kNoFlagSource) break;
          op.kind = group == 0 ? Instruction::RotateLeft : Instruction::RotateRight;
          if (opcode == 0xd3) op.rhs = Operand{1}; // CL
          else {
            const auto count = opcode == 0xd1 ? 1U : unsigned(bytes[pos++]);
            op.rhs = Operand::literal(count & (op.width * 8 - 1));
          }
        } else {
          // Shifts can keep incoming OF, and variable zero counts can keep all flags.
          if (group < 4 || block.flag_width || block.rotate_carry_index != Block::kNoFlagSource) break;
          op.kind = group == 5 ? Instruction::ShiftRight
              : group == 7 ? Instruction::ShiftArithmetic : Instruction::ShiftLeft;
          op.rhs = opcode == 0xd3 ? Operand{1} : Operand::literal(opcode == 0xd1 || byte_shr ? 1 : bytes[pos++]);
        }
      } else if (opcode == 0x84 || opcode == 0x85) {
        if (opcode == 0x84) {
          // Without REX, encodings 4 through 7 refer to AH, CH, DH and BH.
          if (!rex && (reg.reg >= 4 || (!other.memory && other.reg >= 4))) break;
          op.width = 1;
        }
        op.kind = Instruction::Test;
      } else if (binary_alu) {
        // Read-modify-write uses the guarded RAM callback, never LOCK forms.
        const bool subtract_memory = opcode == 0x29 && op.width == 8;
        const bool add_memory = long_mode && opcode == 0x01 && op.width >= 4;
        if (op.lhs.memory && direct_alu != Instruction::Compare && !subtract_memory && !add_memory) break;
        if (!(opcode & 1)) {
          op.width = 1;
          if (!rex && (reg.reg >= 4 || (!other.memory && other.reg >= 4))) break;
        }
        op.kind = direct_alu;
      }
    } else if (long_mode && !word && opcode >= 0x50 && opcode <= 0x5f) {
      // PUSH r64 / POP r64: a store to [RSP-8] or a load from [RSP], then RSP
      // moves by 8. No flag changes. POP RSP (the loaded value replaces the
      // adjusted RSP) stays with the interpreter.
      const unsigned reg = (opcode & 7U) + ((rex & 1U) ? 8U : 0U);
      const bool push = opcode < 0x58;
      if (!push && reg == 4) break;
      Operand top;
      top.memory = true;
      top.reg = 4;
      top.stack = true;
      op.kind = Instruction::Move;
      op.width = 8;
      if (push) {
        top.displacement = 0xfffffff8U;
        op.lhs = top;
        op.rhs = Operand{reg};
        op.stack_adjust = -8;
      } else {
        op.lhs = Operand{reg};
        op.rhs = top;
        op.stack_adjust = 8;
      }
    } else if (long_mode && !word && !rex && opcode == 0xe8) {
      // CALL rel32: the return address goes to [RSP-8], RSP moves down, and the
      // block ends at the callee like a JMP.
      if (size - pos < 4) break;
      std::uint32_t displacement = 0;
      for (unsigned i = 0; i < 4; ++i) displacement |= std::uint32_t(bytes[pos++]) << (8 * i);
      const auto return_ip = rip + pos;
      const auto target = return_ip + signed_offset(sign_extend(displacement, 4));
      if (!canonical(target)) break;
      Operand top;
      top.memory = true;
      top.reg = 4;
      top.stack = true;
      top.displacement = 0xfffffff8U;
      op.kind = Instruction::Call;
      op.width = 8;
      op.lhs = top;
      op.rhs = Operand::literal(return_ip);
      op.stack_adjust = -8;
      block.target = target;
    } else if (long_mode && !word && !rex && opcode == 0xc3) {
      // RET: the target is loaded from [RSP] and RSP moves up. The block ends;
      // the commit checks the loaded address is canonical before using it.
      Operand top;
      top.memory = true;
      top.reg = 4;
      top.stack = true;
      op.kind = Instruction::Return;
      op.width = 8;
      op.rhs = top;
      op.stack_adjust = 8;
    } else {
      if (rex || word) break;
      unsigned disp_bytes = 1;
      if (opcode == 0x0f && pos < size && bytes[pos] >= 0x80 && bytes[pos] < 0x90) {
        opcode = 0x0f00U | bytes[pos++];
        op.opcode = opcode;
        disp_bytes = 4;
      }
      const bool conditional = (opcode >= 0x70 && opcode <= 0x7f) ||
          (opcode >= 0x0f80 && opcode <= 0x0f8f);
      if (conditional) {
        op.condition = kArmCondition[opcode & 15];
        op.kind = Instruction::Conditional;
      } else if (opcode == 0xeb || opcode == 0xe9) {
        if (opcode == 0xe9) disp_bytes = 4;
        op.kind = Instruction::Jump;
      } else {
        break;
      }
      if (disp_bytes > size - pos) break;
      std::uint32_t displacement = 0;
      for (unsigned i = 0; i < disp_bytes; ++i)
        displacement |= std::uint32_t(bytes[pos++]) << (8 * i);
      const auto target = rip + pos + signed_offset(sign_extend(displacement, disp_bytes));
      if (long_mode && !canonical(target)) break;
      block.target = long_mode ? target : std::uint32_t(target);
    }
    if (long_mode && word && opcode != 0x89 && opcode != 0x8b && op.kind != Instruction::Nop &&
        op.kind != Instruction::Compare && op.kind != Instruction::Test) break;
    // Keep legacy stores terminal except for ordinary DWORD MOVs to a fixed
    // ESP offset. Never extend their staged chain through a stack-base change
    // or another kind of write.
    const bool changes_stack_base = !long_mode && op.writes_register() && op.lhs.reg == 4;
    const bool legacy_store = !long_mode && op.writes_ram();
    const bool chain_stack_store = legacy_store && fixed_stack_base && op.writes_esp_dword();
    if (!long_mode && block.writes && (changes_stack_base || (legacy_store && !chain_stack_store))) break;
    fixed_stack_base &= !changes_stack_base;
    // A guarded RAM arithmetic operation uses the primary flag slots in its callback.
    // Commit it before a subsequent logical operation that inherits its AF.
    if (Instruction::logical(op.kind) && block.auxiliary_index != Block::kNoFlagSource &&
        block.instructions[block.auxiliary_index].writes_ram()) break;
    const bool inc_dec = op.kind == Instruction::Increment || op.kind == Instruction::Decrement;
    if (op.kind == Instruction::Compare || Instruction::logical(op.kind) || Instruction::shift(op.kind) || inc_dec ||
        op.kind == Instruction::Add || op.kind == Instruction::Subtract ||
        op.kind == Instruction::SignedMultiply || op.kind == Instruction::Negate) {
      // INC/DEC can stay with an earlier carry producer if a later
      // operation in this block replaces the carry before it is observed.
      if (!inc_dec) carry_boundary = 0;
      else if (!carry_preserved) {
        // DEC sets ZF for JNZ but preserves the body's carry. Capture that
        // carry in the final native round so the caller can observe it on exit.
        const bool jnz = (size - pos >= 2 && bytes[pos] == 0x75) ||
            (size - pos >= 6 && bytes[pos] == 0x0f && bytes[pos + 1] == 0x85);
        const bool from_rotate = block.rotate_carry_index != Block::kNoFlagSource;
        const bool can_capture = from_rotate ? block.instructions[block.rotate_carry_index].rhs.immediate
            : Instruction::logical(block.flag_op) || block.flag_op == Instruction::Add ||
              block.flag_op == Instruction::Subtract || block.flag_op == Instruction::Compare;
        // A register ADD with a RAM source uses the same saved carry operands
        // as its register form. A later MOV to RAM cannot change those flags.
        const auto& producer = block.instructions[block.flag_index];
        const bool saved_carry = block.register_only ||
            (producer.kind == Instruction::Add && !producer.lhs.memory && producer.rhs.memory && !from_rotate);
        if (op.kind == Instruction::Decrement && op.width >= 4 && jnz &&
            saved_carry && !carry_boundary && can_capture) {
          block.decrement_carry_index = from_rotate ? block.rotate_carry_index : block.flag_index;
        } else if (!long_mode) {
          break;
        } else if (!carry_boundary) {
          carry_boundary = begin;
        }
      }
      block.flag_width = op.width;
      block.flag_op = op.kind == Instruction::Negate ? Instruction::Subtract : op.kind;
      block.flag_index = block.count;
      block.rotate_carry_index = block.rotate_overflow_index = Block::kNoFlagSource;
      if (Instruction::sets_auxiliary(op.kind)) block.auxiliary_index = block.count;
    } else if (Instruction::rotate(op.kind)) {
      ++block.rotates;
      const auto count = op.rhs.immediate_value;
      if (!op.rhs.immediate) {
        ++block.variable_rotates;
        block.rotate_carry_index = block.rotate_overflow_index = block.count;
        if (op.width == 8) block.last_variable_rotate_offset = op.begin;
      } else {
        if (count) block.rotate_carry_index = block.count;
        if (count && op.width == 8) block.last_wide_rotate_offset = op.begin;
        // Match the interpreter's retained OF for counts greater than one.
        if (count == 1) block.rotate_overflow_index = block.count;
      }
    }
    if (op.lhs.memory && op.lhs.reg == Operand::kRipBase)
      op.lhs.immediate_value = rip + pos + signed_offset(op.lhs.displacement);
    if (op.rhs.memory && op.rhs.reg == Operand::kRipBase)
      op.rhs.immediate_value = rip + pos + signed_offset(op.rhs.displacement);
    op.end = pos;
    block.instructions[block.count++] = op;
    block.reads_segment |= op.rhs.segment_prefix != 0;
    block.register_only = block.register_only && !op.lhs.memory &&
        (!op.rhs.memory || op.kind == Instruction::Lea);
    block.size = pos;
    if (op.writes_ram()) {
      block.ram_adds += op.kind == Instruction::Add;
      if (++block.writes == Block::kMaxWrites || (legacy_store && !chain_stack_store)) break;
    }
    if (op.transfers() || op.kind == Instruction::SignedMultiply || op.kind == Instruction::ConditionalMove ||
        op.kind == Instruction::SetCondition || op.kind == Instruction::BitScan) break;
  }
  if (carry_boundary) return decode(bytes, carry_boundary, rip, long_mode, allow_segment_loads);
  // A read-only round can validate a new address with the guarded loader.
  // Repeated stores still require fixed addresses for the pending writes.
  // Legacy execution can repeat only when no segment or memory is accessed.
  block.repeats = (long_mode || block.register_only) && block.target == rip && block.uses_arm_condition() &&
      (!block.writes || fixed_loop_addresses(block));
  // The loop projections and composed laws know the older forms only: a loop
  // that uses NOT or NEG runs round by round in native code instead.
  for (unsigned i = 0; i < block.count && block.repeats; ++i)
    if (block.instructions[i].kind == Instruction::Not || block.instructions[i].kind == Instruction::Negate)
      block.repeats = false;
  return block;
}

// A translation never guesses the effects of an undecoded suffix, and it does
// not need to: the block ends before the first instruction this decoder does
// not own, and the interpreter runs that instruction with the prefix already
// retired, exactly as after RET, CALL or a block cut at sixteen instructions.
// What follows a block cannot change what the block itself does: its bytes
// are validated up to its own size and its flags are published on exit.
// Still rejected whole: a candidate with fewer than two instructions before
// the unfamiliar one (one interpreted instruction costs less than a native
// dispatch) and every protected32 candidate, whose staged stores keep the
// exits listed below.
// Keep decode() available to the interpreter's independently guarded batches.
inline Block decode_jit(const std::uint8_t* bytes, unsigned size, std::uint64_t rip,
                        bool long_mode = true, bool allow_segment_loads = false) {
  auto block = decode(bytes, size, rip, long_mode, allow_segment_loads);
  if (block.size == size || block.count == Block::kMaxInstructions) return block;
  if (block.count) {
    const auto& last = block.instructions[block.count - 1];
    if (last.transfers() ||
        last.kind == Instruction::ConditionalMove || last.kind == Instruction::SignedMultiply ||
        last.kind == Instruction::SetCondition || last.kind == Instruction::BitScan ||
        block.writes == Block::kMaxWrites ||
        (!long_mode && last.writes_ram() && !last.writes_esp_dword())) return block;
  }
  const auto next = bytes[block.size];
  // These are explicit dispatch/flag/IRQ boundaries, not translated opcodes.
  if (next == 0xf4 || next == 0xfa || next == 0xfb || next == 0x9c || next == 0x9d ||
      next == 0x9e || next == 0x9f || next == 0xc3 || next == 0xc2 || next == 0xe8 ||
      next == 0xcf || next == 0xcc || next == 0xcd) return block;
  if (next == 0x0f && size - block.size >= 2) {
    const auto second = bytes[block.size + 1];
    if (second == 0x31 || second == 0xa2 || second == 0x32 || second == 0x30 ||
        second == 0x20 || second == 0x22 || second == 0x05 || second == 0x07) return block;
  }
  if (long_mode && block.count > 1) {
    block.prefix = true;
    return block;
  }
  block.rejected = true;
  return block;
}

}  // namespace cosmic_pc::ether_arm64

// Laplace 11: each decoded instruction states its law, and the composer makes the law of the block.
#include "x86_laws.hpp"
#include "mundo_x/laplace/bit_induction.hpp"

namespace cosmic_pc::ether_arm64 {

// An affine register transition F has linear differences modulo its register width.
// If its third difference is zero for the current state, every subsequent
// difference of that order is zero too. Run the final round normally so its
// branch and all x86 flags can be retired by either execution path.
struct RegisterStateVector {
  static constexpr unsigned kMinRounds = 32;
  static constexpr unsigned kRegisters = 16;
  using Registers = std::array<std::uint64_t, kRegisters>;

  unsigned counter = kRegisters;
  unsigned written_registers = 0;
  unsigned rotate_left = 0, rotate_right = 0;
  unsigned compare_register = kRegisters;
  // Laplace 10. Ether's description of a counting loop is its law: every
  // round moves registers by amounts that do not depend on the round, then
  // compares one of them against a bound that stays and branches back. The
  // rounds are composed from that law; none of them is observed.
  bool compare_exit = false;
  // The compared register moves by literals only: its step is known before any round.
  bool exit_static = false;
  // The counter is the right operand: CMP bound,counter.
  bool exit_mirrored = false;
  std::uint64_t exit_step = 0;

  static RegisterStateVector build(const Block& block) noexcept {
    if (!block.repeats || !block.register_only || block.count < 2) return {};
    const auto& branch = block.instructions[block.count - 1];
    const auto& last = block.instructions[block.count - 2];
    if (block.long_mode && block.count == 4 && branch.kind == Instruction::Conditional &&
        (branch.opcode & 15) == 15 && block.flag_index == 2) { // x86 JG
      const auto& difference = block.instructions[0];
      const auto& increment = block.instructions[1];
      if (difference.kind == Instruction::Subtract && difference.width == 8 &&
          !difference.rhs.immediate && difference.lhs.reg < kRegisters &&
          difference.rhs.reg < kRegisters && difference.lhs.reg != difference.rhs.reg &&
          increment.kind == Instruction::Increment && increment.width == 8 &&
          increment.lhs.reg == difference.rhs.reg &&
          last.kind == Instruction::Compare && last.width == 8 && !last.rhs.immediate &&
          last.lhs.reg == difference.lhs.reg && last.rhs.reg == difference.rhs.reg)
        return {difference.rhs.reg, 0, 0, 0, difference.lhs.reg};
    }
    if (const auto law = build_compare_exit(block); law.compare_exit) return law;
    const bool countdown = last.kind == Instruction::Decrement || (last.kind == Instruction::Subtract &&
        last.rhs.immediate && last.rhs.immediate_value == 1);
    if (branch.kind != Instruction::Conditional || (branch.opcode & 15) != 5 || // x86 JNZ
        block.flag_index != block.count - 2 || !countdown ||
        (last.width != 4 && (!block.long_mode || last.width != 8)) ||
        last.lhs.reg >= kRegisters)
      return {};

    // A single dword ADD/SUB has a closed form modulo 2^32 in either mode.
    // Mixed-width bodies still need every individual x86 write to zero-extend.
    const bool dword_sum = single_add_sub(block) && block.instructions[0].width == 4;
    const unsigned body_width = block.long_mode && !dword_sum ? 8 : 4;
    unsigned written = 0, read = 0, left = 0, right = 0;
    for (unsigned i = 0; i + 2 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      if (op.width != body_width || op.lhs.reg >= kRegisters || op.lhs.reg == last.lhs.reg ||
          op.rhs.memory) return {};
      const auto destination = 1U << op.lhs.reg;
      if (Instruction::rotate(op.kind)) {
        // CL may change only through the loop's final DEC-equivalent SUB.
        constexpr unsigned rcx = 1;
        if (!block.long_mode || last.lhs.reg != rcx || op.rhs.immediate ||
            op.rhs.reg != rcx || ((left | right) & destination)) return {};
        (op.kind == Instruction::RotateLeft ? left : right) |= destination;
        continue;
      }
      written |= destination;
      if (op.kind == Instruction::Increment || op.kind == Instruction::Decrement) continue;
      if (op.kind != Instruction::Move && op.kind != Instruction::Add &&
          op.kind != Instruction::Subtract) return {};
      if (!op.rhs.immediate) {
        if (op.rhs.reg >= kRegisters || (op.rhs.reg == last.lhs.reg && op.width != last.width)) return {};
        read |= 1U << op.rhs.reg;
      }
    }
    // A rotated value must not participate in the affine register recurrence.
    if ((left | right) & (read | written)) return {};
    return {last.lhs.reg, written, left, right};
  }

  // x86 condition codes whose taken branch keeps a counting loop going.
  static bool exit_condition(unsigned condition) noexcept {
    switch (condition) {
      case 2: case 3: case 5: case 6: case 7: case 12: case 13: case 14: case 15: return true;
      default: return false;
    }
  }
  static bool plain_register(const Operand& operand) noexcept {
    return !operand.memory && !operand.immediate && !operand.high_byte && operand.reg < kRegisters;
  }
  static std::uint64_t low_bits(unsigned bits) noexcept {
    return bits >= 64 ? UINT64_MAX : (std::uint64_t{1} << bits) - 1;
  }
  // The width at which the body writes each register, zero for one it leaves alone.
  using Widths = std::array<std::uint8_t, kRegisters>;
  static bool body_widths(const Block& block, Widths& width) noexcept {
    width.fill(0);
    for (unsigned i = 0; i + 2 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      const bool unary = op.kind == Instruction::Increment || op.kind == Instruction::Decrement;
      if (!unary && op.kind != Instruction::Move && op.kind != Instruction::Add &&
          op.kind != Instruction::Subtract) return false;
      if ((op.width != 1 && op.width != 4 && op.width != 8) || !plain_register(op.lhs) ||
          (!unary && !op.rhs.immediate && !plain_register(op.rhs))) return false;
      auto& own = width[op.lhs.reg];
      if (own && own != op.width) return false;
      own = static_cast<std::uint8_t>(op.width);
    }
    return true;
  }
  // The law holds when each register is written at one width and nothing
  // reads a register wider than the body writes it. Then, for every width w,
  // the low w bits of the registers written at least that wide evolve by one
  // affine map modulo 2^w. A dword write clears the upper half and a byte
  // write keeps the rest, so a wider read of either would not be affine.
  static RegisterStateVector build_compare_exit(const Block& block) noexcept {
    if (!block.long_mode || block.count < 3 || block.flag_index != block.count - 2) return {};
    const auto& branch = block.instructions[block.count - 1];
    const auto& compare = block.instructions[block.count - 2];
    if (branch.kind != Instruction::Conditional || !exit_condition(branch.opcode & 15) ||
        compare.kind != Instruction::Compare || !plain_register(compare.lhs) ||
        (!compare.rhs.immediate && !plain_register(compare.rhs))) return {};
    Widths width;
    if (!body_widths(block, width)) return {};
    RegisterStateVector law;
    law.exit_mirrored = !width[compare.lhs.reg] && !compare.rhs.immediate;
    const auto moving = law.exit_mirrored ? compare.rhs.reg : compare.lhs.reg;
    const auto& fixed = law.exit_mirrored ? compare.lhs : compare.rhs;
    if (width[moving] < compare.width || (!fixed.immediate && width[fixed.reg])) return {};
    law.compare_exit = law.exit_static = true;
    for (unsigned i = 0; i + 2 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      const bool unary = op.kind == Instruction::Increment || op.kind == Instruction::Decrement;
      if (!unary && !op.rhs.immediate && width[op.rhs.reg] && width[op.rhs.reg] < op.width) return {};
      law.written_registers |= 1U << op.lhs.reg;
      if (op.lhs.reg != moving) continue;
      if (op.kind == Instruction::Increment) ++law.exit_step;
      else if (op.kind == Instruction::Decrement) --law.exit_step;
      else if (op.kind == Instruction::Add && op.rhs.immediate) law.exit_step += op.rhs.immediate_value;
      else if (op.kind == Instruction::Subtract && op.rhs.immediate) law.exit_step -= op.rhs.immediate_value;
      else law.exit_static = false;
    }
    return law;
  }
  // The register operations of one round, with the processor's write rules.
  static void round(const Block& block, Registers& registers) noexcept {
    for (unsigned i = 0; i + 2 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      auto& target = registers[op.lhs.reg];
      auto value = target;
      if (op.kind == Instruction::Increment) ++value;
      else if (op.kind == Instruction::Decrement) --value;
      else {
        const auto source = op.rhs.immediate ? op.rhs.immediate_value : registers[op.rhs.reg];
        value = op.kind == Instruction::Move ? source : op.kind == Instruction::Add ? value + source : value - source;
      }
      target = op.width == 8 ? value : op.width == 4 ? std::uint64_t(std::uint32_t(value))
          : (target & ~std::uint64_t{0xff}) | (value & 0xff);
    }
  }
  // How many consecutive rounds take the branch, starting with a round whose
  // compared value is `value`, when that value moves by `step` each round and
  // the bound stays. Arithmetic is modulo 2^bits, as the compare sees it.
  // Every counted value lies on the near side of the bound, so none of them
  // wraps. The answer may be short of the truth, never beyond it: the round
  // after the skipped ones runs normally and decides the branch for real.
  static std::uint64_t leading_taken(unsigned condition, std::uint64_t value, std::uint64_t step,
                                     std::uint64_t bound, unsigned bits) noexcept {
    const auto mask = low_bits(bits);
    const auto sign = std::uint64_t{1} << (bits - 1);
    value &= mask;
    step &= mask;
    bound &= mask;
    if (!step) return 0;
    const bool up = !(step & sign);
    const auto stride = up ? step : (0 - step) & mask;
    if (condition >= 12) {  // signed order is unsigned order with the sign bit flipped
      value ^= sign;
      bound ^= sign;
      condition = condition == 12 ? 2 : condition == 13 ? 3 : condition == 14 ? 6 : 7;
    }
    const auto and_one = [](std::uint64_t count) { return count == UINT64_MAX ? count : count + 1; };
    switch (condition) {
      case 2: return up && value < bound ? (bound - value - 1) / stride + 1 : 0;         // below
      case 6: return up && value <= bound ? and_one((bound - value) / stride) : 0;       // below or equal
      case 7: return !up && value > bound ? (value - bound - 1) / stride + 1 : 0;        // above
      case 3: return !up && value >= bound ? and_one((value - bound) / stride) : 0;      // above or equal
      case 5: {                                                                          // not equal
        const auto distance = (up ? bound - value : value - bound) & mask;
        if (!distance) return 0;
        return distance % stride ? distance / stride + 1 : distance / stride;
      }
      default: return 0;
    }
  }
  // Why a loop under the law was not answered this time: too few rounds
  // were left (or granted) for an answer to be worth one, or the registers
  // it met do not move by a fixed step (a sum that doubles, a step that is
  // itself changing).
  enum class ExitDecline : unsigned char { None, FewRounds, NotFixedStep };
  // The state after rounds - 1 rounds. The caller runs the last one normally,
  // so its compare, its flags and its branch are the processor's own.
  unsigned project_exit(const Block& block, const std::uint64_t* initial, unsigned limit, Registers& tail,
                        unsigned minimum_rounds = kMinRounds, ExitDecline* why = nullptr) const noexcept {
    if (!compare_exit) return 0;
    const auto decline = [why](ExitDecline cause) {
      if (why) *why = cause;
      return 0U;
    };
    if (limit < minimum_rounds) return decline(ExitDecline::FewRounds);
    const auto& compare = block.instructions[block.count - 2];
    // a < b is b > a: with the counter on the right the condition is read from the other side.
    static constexpr std::uint8_t kMirror[16] = {0, 0, 7, 6, 0, 5, 3, 2, 0, 0, 0, 0, 15, 14, 13, 12};
    const auto code = block.instructions[block.count - 1].opcode & 15;
    const unsigned condition = exit_mirrored ? kMirror[code] : code;
    const unsigned bits = compare.width * 8;
    const auto moving = exit_mirrored ? compare.rhs.reg : compare.lhs.reg;
    const auto& fixed = exit_mirrored ? compare.lhs : compare.rhs;
    const auto bound = fixed.immediate ? fixed.immediate_value : initial[fixed.reg];
    const auto reach = [&](std::uint64_t first_compared, std::uint64_t step) {
      const auto taken = leading_taken(condition, first_compared, step, bound, bits);
      return static_cast<unsigned>(std::min<std::uint64_t>(taken == UINT64_MAX ? taken : taken + 1, limit));
    };
    // With a known step a loop near its end is turned away for one division, before any round is composed.
    if (exit_static && reach(initial[moving] + exit_step, exit_step) < minimum_rounds)
      return decline(ExitDecline::FewRounds);
    Registers once;
    std::copy_n(initial, kRegisters, once.begin());
    round(block, once);
    const auto step = once[moving] - initial[moving];
    const auto rounds = reach(once[moving], step);
    if (rounds < minimum_rounds) return decline(ExitDecline::FewRounds);
    auto twice = once;
    round(block, twice);
    auto thrice = twice;
    round(block, thrice);
    const auto compared = low_bits(bits);
    if (((twice[moving] - once[moving] - step) & compared) ||
        ((thrice[moving] - twice[moving] - step) & compared)) return decline(ExitDecline::NotFixedStep);
    Widths width;
    if (!body_widths(block, width)) return 0;
    const auto skipped = std::uint64_t(rounds - 1);
    const auto pairs = skipped * (skipped - 1) / 2;
    for (unsigned i = 0; i < kRegisters; ++i) {
      if (!width[i]) { tail[i] = initial[i]; continue; }
      const auto mask = low_bits(width[i] * 8U);
      const auto first = once[i] - initial[i];
      const auto second = twice[i] - once[i];
      const auto delta = second - first;
      // A third difference of zero here is zero in every later round: the map is affine.
      if ((thrice[i] - twice[i] - second - delta) & mask) return decline(ExitDecline::NotFixedStep);
      tail[i] = (once[i] & ~mask) | ((initial[i] + skipped * first + pairs * delta) & mask);
    }
    return rounds;
  }

  unsigned project_tail(const Block& block, const std::uint64_t* initial,
                        unsigned limit, Registers& tail,
                        unsigned minimum_rounds = kMinRounds) const noexcept {
    if (counter == kRegisters || limit < minimum_rounds) return 0;
    const bool narrow = block.instructions[block.count - 2].width == 4;
    const auto before = narrow ? std::uint64_t(std::uint32_t(initial[counter])) : initial[counter];
    // A zero counter wraps; its next zero is beyond an unsigned run budget.
    const auto rounds = before && before < limit ? unsigned(before) : limit;
    if (rounds < minimum_rounds) return 0;

    const auto skipped = std::uint64_t(rounds - 1);
    const auto pairs = skipped * (skipped - 1) / 2;
    const auto& first_op = block.instructions[0];
    if (single_add_sub(block)) {
      const std::uint64_t mask = first_op.width == 4 ? UINT32_MAX : UINT64_MAX;
      std::copy_n(initial, kRegisters, tail.begin());
      auto& result = tail[first_op.lhs.reg];
      if (!first_op.rhs.immediate && first_op.rhs.reg == first_op.lhs.reg) {
        // Self-add doubles modulo the x86 width. Self-subtract clears it.
        result = first_op.kind == Instruction::Add && skipped < first_op.width * 8
            ? (result << skipped) & mask : 0;
      } else {
        const auto& source = first_op.rhs;
        const auto sum = !source.immediate && source.reg == counter
            ? skipped * before - pairs
            : skipped * (source.immediate ? source.immediate_value : initial[source.reg]);
        result = (first_op.kind == Instruction::Add ? result + sum : result - sum) & mask;
      }
      tail[counter] = (before - skipped) & (narrow ? UINT32_MAX : UINT64_MAX);
      return rounds;
    }
    const std::uint64_t mask = block.long_mode ? UINT64_MAX : UINT32_MAX;
    Registers once;
    std::copy_n(initial, kRegisters, once.begin());
    body(block, once);
    auto twice = once;
    body(block, twice);
    auto thrice = twice;
    body(block, thrice);

    for (unsigned i = 0; i < kRegisters; ++i) {
      if (!(written_registers & (1U << i))) {
        tail[i] = initial[i];
        continue;
      }
      const auto first = once[i] - initial[i];
      const auto second = twice[i] - once[i];
      const auto delta = second - first;
      if (((thrice[i] - twice[i] - second - delta) & mask) != 0) return 0;
      tail[i] = (initial[i] + skipped * first + pairs * delta) & mask;
    }
    if (rotate_left || rotate_right) {
      // The skipped CL counts form a descending sequence. Reducing the sum
      // modulo 64 also handles wrap in ECX/RCX and masking CL to six bits.
      const auto amount = unsigned((skipped * before - pairs) & 63U);
      if (amount) {
        for (unsigned i = 0; i < kRegisters; ++i) {
          const auto bit = 1U << i;
          const auto value = initial[i];
          if (rotate_left & bit) tail[i] = (value << amount) | (value >> (64 - amount));
          if (rotate_right & bit) tail[i] = (value >> amount) | (value << (64 - amount));
        }
      }
    }
    tail[counter] = before - skipped;
    if (narrow) tail[counter] = std::uint32_t(tail[counter]);
    return rounds;
  }

  unsigned project_compare(const std::uint64_t* initial, unsigned limit,
                           std::uint64_t& lhs, std::uint64_t& rhs) const noexcept {
    // This four-instruction loop can project within the 32-step SMP quantum.
    constexpr unsigned min_rounds = 4;
    if (limit < min_rounds) return 0;
    const auto value = initial[compare_register], start = initial[counter];
    if (value > INT64_MAX || start > INT64_MAX) return 0;
    limit = unsigned(std::min<std::uint64_t>(limit, INT64_MAX - start));
    if (limit < min_rounds) return 0;

    // After n rounds, JG is taken iff value > (n+1)*start + n*(n+1)/2.
    // Compare before multiplying by start so even large signed values fit.
    const auto continues = [&](std::uint64_t n) {
      const auto sum = n * (n + 1) / 2;
      return sum < value && start <= (value - sum - 1) / (n + 1);
    };
    unsigned rounds = limit;
    if (!continues(limit)) {
      if (!continues(min_rounds - 1)) return 0;
      unsigned first = min_rounds;
      while (first < rounds) {
        const auto middle = first + (rounds - first) / 2;
        if (continues(middle)) first = middle + 1;
        else rounds = middle;
      }
    }
    const auto n = std::uint64_t(rounds);
    // The previous comparison was true. The final subtraction cannot
    // underflow, so both operands of the final signed CMP are nonnegative.
    lhs = value - n * start - n * (n - 1) / 2;
    rhs = start + n;
    return rounds;
  }

 private:
  static bool single_add_sub(const Block& block) noexcept {
    const auto kind = block.instructions[0].kind;
    return block.count == 3 && (kind == Instruction::Add || kind == Instruction::Subtract);
  }

  static void body(const Block& block, Registers& registers) noexcept {
    for (unsigned i = 0; i + 2 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop || Instruction::rotate(op.kind)) continue;
      auto& left = registers[op.lhs.reg];
      if (op.kind == Instruction::Increment) {
        ++left;
        continue;
      }
      if (op.kind == Instruction::Decrement) {
        --left;
        continue;
      }
      const auto right = op.rhs.immediate ? op.rhs.immediate_value : registers[op.rhs.reg];
      switch (op.kind) {
        case Instruction::Move: left = right; break;
        case Instruction::Add: left += right; break;
        case Instruction::Subtract: left -= right; break;
        default: break;
      }
    }
    const auto& countdown = block.instructions[block.count - 2];
    auto& count = registers[countdown.lhs.reg];
    --count;
    if (countdown.width == 4) count = std::uint32_t(count);
  }
};

// Fixed operands turn each bit of an independent register into an identity,
// a negation or a constant. Compose the body once and use parity to project
// the skipped rounds. The caller executes the last round to recover flags.
inline unsigned project_bitwise_tail(const Block& block, const std::uint64_t* initial,
                                    unsigned limit, RegisterStateVector::Registers& tail,
                                    unsigned minimum_rounds) noexcept {
  if (!block.repeats || !block.register_only || block.count < 3) return 0;
  const auto& branch = block.instructions[block.count - 1];
  const auto& countdown = block.instructions[block.count - 2];
  const auto end_of_body = block.count - 2;
  const auto counter = countdown.lhs.reg;
  if (branch.kind != Instruction::Conditional || (branch.opcode & 15) != 5 ||
      block.flag_index != end_of_body || counter >= RegisterStateVector::kRegisters ||
      (countdown.width != 4 && countdown.width != 8) ||
      (countdown.kind != Instruction::Decrement &&
       !(countdown.kind == Instruction::Subtract && countdown.rhs.immediate &&
         countdown.rhs.immediate_value == 1)))
    return 0;

  unsigned written = 1U << counter;
  for (unsigned i = 0; i < end_of_body; ++i) {
    const auto& op = block.instructions[i];
    if (op.kind == Instruction::Nop) continue;
    if (op.lhs.reg >= RegisterStateVector::kRegisters || op.lhs.reg == counter ||
        (op.width != 4 && op.width != 8) ||
        (op.kind != Instruction::Move && op.kind != Instruction::And &&
         op.kind != Instruction::Or && op.kind != Instruction::Xor))
      return 0;
    written |= 1U << op.lhs.reg;
  }
  if (written == (1U << counter)) return 0;

  const auto counter_mask = countdown.width == 4 ? std::uint64_t(UINT32_MAX) : UINT64_MAX;
  const auto count = initial[counter] & counter_mask;
  const auto rounds = count && count < limit ? unsigned(count) : limit;
  if (rounds < minimum_rounds) return 0;
  RegisterStateVector::Registers passthrough, flip{};
  passthrough.fill(UINT64_MAX);
  for (unsigned i = 0; i < end_of_body; ++i) {
    const auto& op = block.instructions[i];
    if (op.kind == Instruction::Nop) continue;
    if (!op.rhs.immediate &&
        (op.rhs.reg >= RegisterStateVector::kRegisters || (written & (1U << op.rhs.reg))))
      return 0;

    const auto width_mask = op.width == 4 ? std::uint64_t(UINT32_MAX) : UINT64_MAX;
    const auto source = (op.rhs.immediate ? op.rhs.immediate_value : initial[op.rhs.reg]) & width_mask;
    auto keep = width_mask;
    auto invert = source;
    switch (op.kind) {
      case Instruction::Move: keep = 0; break;
      case Instruction::And: keep = source; invert = 0; break;
      case Instruction::Or: keep ^= source; break;
      case Instruction::Xor: break;
      default: return 0;
    }
    passthrough[op.lhs.reg] &= keep;
    flip[op.lhs.reg] = (flip[op.lhs.reg] & keep) ^ invert;
  }

  const auto skipped = rounds - 1;
  for (unsigned i = 0; i < RegisterStateVector::kRegisters; ++i) {
    const auto changed = (skipped & 1U) ? flip[i] : flip[i] & ~passthrough[i];
    tail[i] = (initial[i] & passthrough[i]) ^ changed;
  }
  tail[counter] = (count - skipped) & counter_mask;
  return rounds;
}

// A worker keeps a bounded view of the ordinary bytes used by one x86 loop.
// Distinct words in the same guest page are independent. Publication runs
// under the board bus and rechecks every original input at byte precision.
struct RamView {
  struct Word {
    std::uint64_t linear, physical, original;
    unsigned spec, width;
    bool input;
  };
  std::array<Word, Block::kMaxInstructions * 2> words;
  unsigned count = 0;

  const Word* find(std::uint64_t linear, unsigned spec) const noexcept {
    for (unsigned i = 0; i < count; ++i)
      if (words[i].linear == linear && words[i].spec == spec) return &words[i];
    return nullptr;
  }
  const Word* add(Word word) noexcept {
    if (count == words.size()) return nullptr;
    words[count] = word;
    return &words[count++];
  }
  template <class Read> bool inputs_unchanged(Read read) const {
    for (unsigned i = 0; i < count; ++i) {
      const auto& word = words[i];
      if (word.input && read(word.physical, word.width) != word.original) return false;
    }
    return true;
  }
};

#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
struct PendingRamWrites {
  struct Store {
    std::uint64_t physical, value;
    unsigned width;
  };
  std::array<Store, Block::kMaxWrites> stores;
  std::uint64_t code_first, code_end;
  unsigned count;

  bool stage(std::uint64_t physical, unsigned width, std::uint64_t value) noexcept {
    // A store to the executing bytes would change a later x86 fetch.
    if (physical < code_end && code_first < physical + width) return false;
    for (unsigned i = count; i > 0; --i) {
      const auto& store = stores[i - 1];
      if (store.physical != physical || store.width != width) continue;
      // The new store covers the older store completely. Place it after
      // intermediate partial aliases so loads still read the newest bytes.
      if (i < count) std::move(stores.begin() + i, stores.begin() + count, stores.begin() + i - 1);
      stores[count - 1] = {physical, value, width};
      return true;
    }
    if (count == stores.size()) return false;
    stores[count++] = {physical, value, width};
    return true;
  }

  template <class Read>
  std::uint64_t load(std::uint64_t address, unsigned width, Read&& read) const {
    const auto end = address + width;
    for (unsigned i = count; i > 0; --i) {
      const auto& store = stores[i - 1];
      const auto store_end = store.physical + store.width;
      if (store_end <= address || end <= store.physical) continue;
      if (address >= store.physical && end <= store_end)
        return (store.value >> (8 * (address - store.physical))) & mask(width);
      break;
    }
    auto result = read();
    for (unsigned i = 0; i < count; ++i) {
      const auto& store = stores[i];
      const auto first = std::max(address, store.physical);
      const auto last = std::min(end, store.physical + store.width);
      if (first >= last) continue;
      const auto bits = mask(static_cast<unsigned>(last - first));
      const auto shift = 8 * (first - address);
      const auto value = store.value >> (8 * (first - store.physical));
      result = (result & ~(bits << shift)) | ((value & bits) << shift);
    }
    return result;
  }

 private:
  static std::uint64_t mask(unsigned width) noexcept {
    return width == 8 ? UINT64_MAX : (std::uint64_t{1} << (width * 8)) - 1;
  }
};

inline constexpr unsigned kResidentReadPageBytes = 4096;

struct ResidentReadPage {
  const std::uint8_t* bytes = nullptr;
  std::uint64_t linear = 0;
  const std::uint8_t* xor_base = nullptr;
};

struct ResidentReadPages {
  ResidentReadPage recent, previous;
};

struct Frame {
  using Read = unsigned (*)(Frame*, std::uint64_t, unsigned) noexcept;
  using Write = unsigned (*)(Frame*, std::uint64_t, unsigned, std::uint64_t) noexcept;
  using ChainNext = const void* (*)(Frame*, unsigned) noexcept;
  std::array<std::uint64_t, 16> regs;
  std::uint64_t left = 0, right = 0, loaded = 0;
  std::uint64_t carry_left, carry_right;
  std::uint64_t auxiliary_left, auxiliary_right, rotate_carry_result, rotate_overflow_result;
  std::uint64_t conditional_source;
  Read read;
  Write write;
  void* cpu;
  PendingRamWrites* pending = nullptr;
  unsigned loop_remaining = 1;
  unsigned rotate_count;
  std::uint64_t* guest_regs;
  ResidentReadPages resident;
  unsigned resident_read_hits = 0, resident_read_misses = 0, ram_read_callbacks = 0;
  unsigned state_vector_rounds = 0;
  bool reuse_resident_reads = false;
  bool resident_ram_unavailable = false;
  std::uint64_t fs_base, gs_base;
  ChainNext chain_next = nullptr;
  void* chain_current = nullptr;
  unsigned chain_remaining = 0, chain_retired = 0, chain_blocks = 0;
  bool chain_serial = false;
  std::uint64_t chain_page_epoch = 0;
  // Rounds answered by the law of a loop that counts to a bound, among state_vector_rounds.
  unsigned evolution_rounds = 0;
  // The processor's switch for that law, copied in when the frame is prepared.
  bool evolution_law = true;
  // Loops under the law that were not answered in this dispatch, by cause.
  unsigned evolution_few_rounds = 0, evolution_not_fixed = 0;
  // Laplace 11: rounds answered by a law the composer built, among state_vector_rounds;
  // loops it had a law for and did not answer, by cause; and the processor's switch.
  unsigned composed_rounds = 0, binary_doubling_rounds = 0;
  unsigned bit_rounds=0,bit_trials=0,bit_answers=0;
  bool bit_enabled=false;
  std::array<std::uint8_t, std::size_t(mundo_x::laplace::Plan::Decline::Count)> composer_declined{};
  // Retained on a private frame; discarded when the frame is invalidated.
  std::array<std::uint8_t, RegisterStateVector::kMinRounds> short_guest_exits{};
  unsigned staged_before_short_exit = 0;
  bool law_composer = false;
  // Ask the composed law before the older ones (they answer the same; this proves it).
  bool composer_first = false;
  // The address a translated RET loaded; it becomes RIP after the block.
  std::uint64_t return_target = 0;
  // Chains with memory links: the dispatcher's staging storage, reused by
  // every link that stages stores, and whether a link's RAM guard failed (the
  // chain then ends before that block, which retires nothing).
  PendingRamWrites* chain_pending = nullptr;
  bool chain_failed = false;
  bool substituted = false;
  bool terminal_hit = false;
  bool extended_hit = false;
  bool recorded_decline = false;
  Terminal::Word* capture_word = nullptr;
  // Staged in a private frame just like the guest GPRs. Only count work
  // after the code version, epoch and the native tail have been accepted.
  bool quantum_enabled=false;
  unsigned quantum_peak=0,quantum_graphs=0,quantum_rounds=0;
};

class CodeArenaError : public std::exception {
 public:
  explicit CodeArenaError(const char* operation) noexcept : operation_(operation) {}
  const char* what() const noexcept override { return operation_; }

 private:
  const char* operation_;
};

// The emitter is bounded by decoded instructions. Guest bytes are never
// mapped as host instructions. Only the guarded RAM accessor can supply
// a resident page, and generated loads check the address stays inside it.
class Emitter {
 public:
  struct Words {
    const std::uint32_t* start;
    std::size_t count;
    const std::uint32_t* data() const noexcept { return start; }
    std::size_t size() const noexcept { return count; }
    const std::uint32_t* begin() const noexcept { return start; }
    const std::uint32_t* end() const noexcept { return start + count; }
  };

  explicit Emitter(const Block& block, bool use_resident_reads = true)
      : long_mode_(block.long_mode), register_only_(block.register_only),
        inline_ram_reads_(use_resident_reads && block.long_mode && !block.writes && !block.register_only) {
    emit(0xd50324df); // BTI jc: both the C++ call and a guarded native tail jump.
    if (register_only_) {
      // Leaf blocks never call a memory helper. X12 holds the frame and X13
      // holds the guest register file without saving any host registers.
      emit(0xaa0003ec); // MOV X12,X0
      load(13, offsetof(Frame, guest_regs));
    } else {
      emit(0xa9bf7bf3); // STP X19,X30,[SP,#-16]!
      emit(0xaa0003f3); // MOV X19,X0
    }
    const auto loop_start = static_cast<std::int32_t>(word_count_);
    const auto fusion = block.branch_fusion();
    const Instruction* result_in_x9 = nullptr;
    for (unsigned i = 0; i < block.count; ++i) {
      const auto& op = block.instructions[i];
      const auto* previous_result = std::exchange(result_in_x9, nullptr);
      const auto* next = i + 1 < block.count ? &block.instructions[i + 1] : nullptr;
      const bool capture_flags = block.flag_width && i == block.flag_index;
      const unsigned flag_slot = capture_flags ? offsetof(Frame, left)
          : i == block.auxiliary_index ? offsetof(Frame, auxiliary_left)
          : i == block.decrement_carry_index && !Instruction::logical(op.kind) ? offsetof(Frame, carry_left) : 0;
      if (op.writes_ram()) {
        const auto access = op.kind == Instruction::Subtract ? kMemoryAluAccess | kSubtractAccess
            : op.kind == Instruction::Add ? kMemoryAluAccess : 0;
        prepare_access(op.lhs, op.width, access);
        if (op.rhs.immediate) literal(3, op.rhs.immediate_value, op.width);
        else load(3, op.rhs.reg * 8, op.width);
        call(offsetof(Frame, write));
      } else if (op.kind == Instruction::Return) {
        read(op.rhs, 8);
        store(9, offsetof(Frame, return_target));
      } else if (op.kind == Instruction::Move || op.kind == Instruction::MoveByte ||
                 op.kind == Instruction::MoveZeroExtend) {
        read(op.rhs, op.width, previous_result);
        const auto width = op.kind == Instruction::MoveZeroExtend || op.width >= 4 ? 8 : op.width;
        store_result(op, width, next);
        if (register_only_ && op.width >= 4) result_in_x9 = &op;
      } else if (op.kind == Instruction::MoveSignExtend) {
        const auto source = op.opcode == 0x63 ? 4U : (op.opcode & 1U) ? 2U : 1U;
        read(op.rhs, source);
        const auto wide = op.width == 8 ? 0x80400000U : 0; // sf and N for SBFM X.
        emit(0x13000129U | wide | ((source * 8U - 1U) << 10)); // SXTB/SXTH/SXTW W/X9,W/X9
        store(9, op.lhs.reg * 8);
      } else if (op.kind == Instruction::Lea) {
        address(op.rhs, 9);
        if (op.width == 4) emit(0x2a0903e9); // MOV W9,W9 clears the upper half.
        store(9, op.lhs.reg * 8, op.width == 2 ? 2 : 8);
      } else if (op.kind == Instruction::ConditionalMove) {
        // The condition is evaluated after the x86 flags have been committed.
        read(op.rhs, op.width);
        store(9, offsetof(Frame, conditional_source));
      } else if (op.kind == Instruction::Not) {
        read(op.lhs, op.width);
        emit(op.width == 8 ? 0xaa2903e9U : 0x2a2903e9U); // MVN X/W9,X/W9
        store(9, op.lhs.reg * 8);
      } else if (op.kind == Instruction::Negate) {
        read(op.lhs, op.width);
        if (flag_slot) store_flag_operands(31, 9, flag_slot); // the operands of SUB 0,r
        emit(op.width == 8 ? 0xcb0903e9U : 0x4b0903e9U); // NEG X/W9,X/W9
        store(9, op.lhs.reg * 8);
      } else if (op.kind == Instruction::BitScan) {
        // BSF = CLZ(RBIT(src)), BSR counts from the opposite end.
        // CLZ(0) is the operand width, an unambiguous zero sentinel.
        read(op.rhs, op.width);
        const auto sf = op.width == 8 ? 0x80000000U : 0U;
        if (op.opcode == 0x0fbc) emit(sf | 0x5ac00129U);  // RBIT W/X9,W/X9
        emit(sf | 0x5ac01129U);                           // CLZ W/X9,W/X9
        store(9, offsetof(Frame, conditional_source));
      } else if (op.kind == Instruction::SetCondition) {
        // Completed after the x86 flags have been committed, like CMOVcc.
      } else if (op.kind == Instruction::SignedMultiply) {
        // The last operation commits through the CPU's exact signed
        // multiplication, including its partial flag update.
        const bool immediate = op.opcode != 0x0faf;
        read(immediate ? op.rhs : op.lhs, op.width);
        store(9, offsetof(Frame, left));
        if (immediate) literal(9, op.multiplier, op.width);
        else read(op.rhs, op.width);
        store(9, offsetof(Frame, right));
      } else if (Instruction::rotate(op.kind)) {
        read(op.lhs, op.width);
        const auto count = unsigned(op.rhs.immediate_value);
        if (!op.rhs.immediate) {
          load(10, op.rhs.reg * 8, 4);
          if (i == block.rotate_carry_index || i == block.rotate_overflow_index)
            store(10, offsetof(Frame, rotate_count), 4);
          if (op.kind == Instruction::RotateLeft) emit(0x4b0a03eaU); // NEG W10,W10
          const auto rorv = op.width == 8 ? 0x9ac02c00U : 0x1ac02c00U;
          emit(rorv | (10U << 16) | (9U << 5) | 9U); // RORV X/W9,X/W9,X/W10
        } else if (count) {
          const auto right = op.kind == Instruction::RotateLeft ? op.width * 8 - count : count;
          const auto extr = op.width == 8 ? 0x93c00000U : 0x13800000U;
          emit(extr | (9U << 16) | (right << 10) | (9U << 5) | 9U); // ROR X/W9,X/W9,#right
        }
        store(9, op.lhs.reg * 8);
        if (i == block.decrement_carry_index) store(9, offsetof(Frame, carry_left));
        else if (i == block.rotate_carry_index) store(9, offsetof(Frame, rotate_carry_result));
        else if (i == block.rotate_overflow_index) store(9, offsetof(Frame, rotate_overflow_result));
      } else if (is_register_alu(op.kind)) {
        register_alu(op, flag_slot, previous_result, next);
        if (register_only_ && op.width >= 4) result_in_x9 = &op;
      } else if (i == block.count - 2 && fusion != Block::BranchFusion::None) {
        // Keep the exact x86 flag producer for deferred architectural reads.
        // X9 stays live until the immediately adjacent branch.
        read(op.lhs, op.width, previous_result);
        if (fusion == Block::BranchFusion::TestZero) {
          store_flag_operands(9, 9, offsetof(Frame, left));
        } else {
          literal(10, op.rhs.immediate_value, op.width);
          store_flag_operands(9, 10, offsetof(Frame, left));
        }
      } else if (op.kind == Instruction::Compare || op.kind == Instruction::Test) {
        // Preserve guarded reads even if later instructions overwrite these flags.
        if (flag_slot || op.lhs.memory) {
          read(op.lhs, op.width, previous_result);
          if (flag_slot) store(9, flag_slot);
        }
        if (flag_slot || op.rhs.memory) {
          read(op.rhs, op.width);
          if (flag_slot) store(9, flag_slot + sizeof(std::uint64_t));
        }
      }
      if (op.stack_adjust) {
        // After the access, which used the old RSP: RSP +/- 8. No flags.
        load(9, 4 * 8);
        emit((op.stack_adjust < 0 ? 0xd1000000U : 0x91000000U) |
             (std::uint32_t(op.stack_adjust < 0 ? -op.stack_adjust : op.stack_adjust) << 10) | (9U << 5) | 9U);
        store(9, 4 * 8);
      }
    }
    const auto& last = block.instructions[block.count - 1];
    if (block.uses_arm_condition()) {
      if (fusion != Block::BranchFusion::None) {
        if (fusion == Block::BranchFusion::CompareImmediate) {
          const auto& compare = block.instructions[block.count - 2];
          const auto wide = compare.width == 8 ? 0x80000000U : 0U;
          const auto immediate = compare.rhs.immediate_value;
          if (compare.width >= 4 && immediate <= 4095) {
            emit(0x7100013fU | wide | (std::uint32_t(immediate) << 10)); // CMP W/X9,#imm
          } else {
            const auto shift = compare.width < 4 ? 32U - 8U * compare.width : 0U;
            if (shift) emit(0x53000129U | ((32U - shift) << 16) | ((31U - shift) << 10));
            emit(0x6b0a013fU | wide | (shift << 10)); // CMP W/X9,W/X10,LSL #shift
          }
        }
        emit(0x52800000); // MOV W0,#0: condition false.
        if (fusion == Block::BranchFusion::TestZero) {
          const auto wide = block.flag_width == 8 ? 0x80000000U : 0U;
          // Invert the guest condition: skip setting W0 when it is false.
          const auto nonzero = (last.opcode & 1U) ? 0U : 0x01000000U;
          emit(0x34000049U | wide | nonzero); // CBZ/CBNZ W/X9,+8 (no NZCV write).
        } else {
          emit(0x54000040U | (last.condition ^ 1U)); // B.!cc +8
        }
        emit(0x52800020); // MOV W0,#1: condition true.
      } else {
        branch_flags(block);
        emit(0x1a9f07e0U | ((last.condition ^ 1U) << 12)); // CSET W0,cc
      }
      if (block.repeats) {
        load(11, offsetof(Frame, loop_remaining), 4);
        emit(0x5100056b); // SUB W11,W11,#1
        store(11, offsetof(Frame, loop_remaining), 4);
        emit(0x34000040); // CBZ W0,+8 (guest branch fell through)
        const auto back = loop_start - static_cast<std::int32_t>(word_count_);
        emit(0x3500000bU | ((static_cast<std::uint32_t>(back) & 0x7ffffU) << 5)); // CBNZ W11,loop_start
      }
      emit(0x11000400); // ADD W0,W0,#1
    } else {
      // MOV W0,#2 (taken: JMP, CALL, RET) or #1 (falls through).
      emit(last.kind == Instruction::Jump || last.kind == Instruction::Call ||
           last.kind == Instruction::Return ? 0x52800040 : 0x52800020);
    }
    const auto epilogue = word_count_;
    const bool links = block.links();
    if (!register_only_) {
      // A memory block keeps the frame in X19, which is restored below: the
      // chain guard takes it from X12, as after a register-only block.
      if (links) emit(0xaa1303ec); // MOV X12,X19
      emit(0xa8c17bf3); // LDP X19,X30,[SP],#16
    }
    if (links) {
      // The optional edge guard retires this block and returns only a verified,
      // already-published destination. The next block is entered by BR, never
      // by the central dispatcher. Keep the original return address on every hop.
      // A failed RAM guard (W0 = 0) also reaches it, so the chain can end there.
      static_assert(offsetof(Frame, chain_next) % 8 == 0 && offsetof(Frame, chain_next) / 8 < 4096);
      emit(0xf9400000U | ((offsetof(Frame, chain_next) / 8) << 10) | (12U << 5) | 16U); // LDR X16,[X12,#chain_next]
      const auto no_chain = word_count_;
      emit(0); // CBZ X16,RET patched below.
      emit(0xa9bf7bec); // STP X12,X30,[SP,#-16]!
      emit(0x2a0003e1); // MOV W1,W0 (outcome)
      emit(0xaa0c03e0); // MOV X0,X12 (frame)
      emit(0xd63f0200); // BLR X16 (edge guard)
      emit(0xa8c17bec); // LDP X12,X30,[SP],#16
      emit(0xaa0003f0); // MOV X16,X0 (published target)
      emit(0xb4000070); // CBZ X16,+12 (chain completed)
      emit(0xaa0c03e0); // MOV X0,X12
      emit(0xd61f0200); // BR X16 (native tail chain)
      emit(0x52800020); // MOV W0,#1; retired count is in Frame.
      code_[no_chain] = 0xb4000010U | (std::uint32_t(word_count_ - no_chain) << 5);
    }
    emit(0xd65f03c0); // RET
    for (unsigned i = 0; i < exits_; ++i) {
      const auto pos = failed_access_[i];
      code_[pos] = 0x34000000U | (std::uint32_t(epilogue - pos) << 5); // CBZ W0
    }
  }

  Words words() const noexcept { return {code_.data(), word_count_}; }

 private:
  // The largest recipe emits two guarded memory operands, their flag
  // operands and a result. Leave room for 64 ARM words per guest op and
  // 64 more for entry, branching, the chain callback and exit.
  static constexpr std::size_t kMaxWords = 64 * (Block::kMaxInstructions + 1);
  std::array<std::uint32_t, kMaxWords> code_;
  std::size_t word_count_ = 0;
  std::array<std::size_t, Block::kMaxInstructions> failed_access_{};
  unsigned exits_ = 0;
  bool long_mode_, register_only_, inline_ram_reads_;

  void branch_flags(const Block& block) {
    const auto width = block.flag_width;
    const auto wide = width == 8 ? 0x80000000U : 0;
    load(9, offsetof(Frame, left), width);
    if (block.flag_op == Instruction::Decrement) {
      emit(0x7100053fU | wide); // CMP W/X9,#1 before DEC.
      return;
    }
    load(10, offsetof(Frame, right), width);
    switch (block.flag_op) {
      case Instruction::Add: emit(0x2b0a013fU | wide); return; // CMN W/X9,W/X10
      case Instruction::Test:
      case Instruction::And: emit(0x6a0a013fU | wide); return; // TST W/X9,W/X10
      case Instruction::Or:
        emit(0x2a0a0129U | wide); // ORR W/X9,W/X9,W/X10
        emit(0x7100013fU | wide); // CMP W/X9,#0
        return;
      case Instruction::Xor: emit(0x6b0a013fU | wide); return; // a ^ b is zero iff a == b.
      default: break;
    }
    // Align 8- and 16-bit CMP operands with ARM's sign bit. This also
    // preserves unsigned order and the overflow of the narrow subtraction.
    const unsigned shift = width < 4 ? 32U - 8U * width : 0;
    if (shift) emit(0x53000129U | ((32U - shift) << 16) | ((31U - shift) << 10)); // LSL W9,W9,#shift
    emit(0x6b0a013fU | wide | (shift << 10)); // CMP W/X9,W/X10,LSL #shift
  }

  static bool is_register_alu(Instruction::Kind kind) {
    return kind == Instruction::Increment || kind == Instruction::Decrement ||
        kind == Instruction::Add || kind == Instruction::Subtract || kind == Instruction::Xor ||
        kind == Instruction::And || kind == Instruction::Or || Instruction::shift(kind);
  }
  static bool can_read_result(const Instruction& producer, const Operand& operand, unsigned width) {
    return !operand.memory && !operand.immediate && !operand.high_byte && operand.reg == producer.lhs.reg &&
        (width == 8 || (width == 4 && producer.width == 4));
  }
  void store_result(const Instruction& op, unsigned width, const Instruction* next) {
    // In a leaf block the next ALU operation can read and overwrite this
    // register through X9. Publish the slot first if its other operand aliases it.
    if (register_only_ && op.width >= 4 && next && is_register_alu(next->kind) &&
        can_read_result(op, next->lhs, next->width) && (next->rhs.immediate || next->rhs.reg != op.lhs.reg))
      return;
    store(9, op.lhs.reg * 8, width);
  }

  void register_alu(const Instruction& op, unsigned flag_slot, const Instruction* previous_result,
                    const Instruction* next) {
    read(op.lhs, op.width, previous_result);
    const auto wide = op.width == 8 ? 0x80000000U : 0;
    const auto dest_width = op.width < 4 ? op.width : 8;
    const bool inc_dec = op.kind == Instruction::Increment || op.kind == Instruction::Decrement;
    const bool add_sub = op.kind == Instruction::Add || op.kind == Instruction::Subtract;
    const bool negative = op.rhs.immediate_value > INT64_MAX;
    const auto amount = inc_dec ? 1 : negative ? 0U - op.rhs.immediate_value : op.rhs.immediate_value;
    if (inc_dec || (add_sub && op.rhs.immediate && amount <= 4095)) {
      if (flag_slot) {
        if (inc_dec) {
          store(9, flag_slot);
        } else {
          literal(10, op.rhs.immediate_value, op.width);
          store_flag_operands(9, 10, flag_slot);
        }
      }
      const bool subtract = (op.kind == Instruction::Decrement || op.kind == Instruction::Subtract) != negative;
      emit(0x11000129U | (subtract ? 0x40000000U : 0) | wide | (std::uint32_t(amount) << 10));
      store_result(op, dest_width, next);
      return;
    }
    const unsigned left = op.rhs.memory ? 10 : 9;
    const unsigned right = op.rhs.memory ? 9 : 10;
    if (op.rhs.memory) {
      // An ordinary-memory callback may clobber both scratch registers.
      const unsigned left_slot = flag_slot ? flag_slot : offsetof(Frame, left);
      store(9, left_slot);
      read(op.rhs, op.width);
      if (flag_slot) store(9, flag_slot + sizeof(std::uint64_t));
      load(10, left_slot, op.width);
    } else {
      read_value(10, op.rhs, op.width);
      if (flag_slot) store_flag_operands(9, 10, flag_slot);
    }
    std::uint32_t alu;
    switch (op.kind) {
      case Instruction::Subtract: alu = 0x4b000000U; break;
      case Instruction::And: alu = 0x0a000000U; break;
      case Instruction::Or: alu = 0x2a000000U; break;
      case Instruction::Xor: alu = 0x4a000000U; break;
      case Instruction::ShiftLeft: alu = 0x1ac02000U; break;
      case Instruction::ShiftRight: alu = 0x1ac02400U; break;
      case Instruction::ShiftArithmetic: alu = 0x1ac02800U; break;
      default: alu = 0x0b000000U; break; // ADD
    }
    emit(alu | wide | (right << 16) | (left << 5) | 9U);
    store_result(op, dest_width, next);
  }

  void emit(std::uint32_t word) {
    if (word_count_ == code_.size()) throw CodeArenaError("ARM64 JIT emitter capacity exceeded");
    code_[word_count_++] = word;
  }
  unsigned base_register(unsigned offset) const noexcept {
    if (!register_only_) return 19;
    return offset < offsetof(Frame, left) ? 13 : 12;
  }
  void load(unsigned reg, unsigned offset, unsigned width = 8) {
    std::uint32_t load_op = 0x39400000U; // LDRB
    if (width == 8) load_op = 0xf9400000U;
    else if (width == 4) load_op = 0xb9400000U;
    else if (width == 2) load_op = 0x79400000U;
    emit(load_op | ((offset / width) << 10) | (base_register(offset) << 5) | reg);
  }
  void store(unsigned reg, unsigned offset, unsigned width = 8) {
    const auto store_op = width == 1 ? 0x39000000U
        : width == 2 ? 0x79000000U : width == 4 ? 0xb9000000U : 0xf9000000U;
    emit(store_op | ((offset / width) << 10) | (base_register(offset) << 5) | reg);
  }
  void store_flag_operands(unsigned left, unsigned right, unsigned offset) {
    static_assert(offsetof(Frame, right) == offsetof(Frame, left) + 8);
    static_assert(offsetof(Frame, carry_right) == offsetof(Frame, carry_left) + 8);
    static_assert(offsetof(Frame, auxiliary_right) == offsetof(Frame, auxiliary_left) + 8);
    static_assert(offsetof(Frame, auxiliary_left) % 8 == 0 && offsetof(Frame, auxiliary_left) / 8 <= 63);
    emit(0xa9000000U | ((offset / 8) << 15) | (right << 10) | (base_register(offset) << 5) | left);
  }
  void address(const Operand& operand, unsigned reg) {
    if (operand.reg == Operand::kRipBase) {
      literal(reg, operand.immediate_value, 8);
      return;
    }
    if (operand.reg == Operand::kNoIndex) emit(0x52800000U | reg); // MOV Wd,#0
    else load(reg, operand.reg * 8);
    const auto regs = (reg << 5) | reg;
    const auto disp = operand.displacement;
    if (disp && disp <= 4095) {
      emit(0x91000000U | (disp << 10) | regs); // ADD Xd,Xd,#disp
    } else if (disp >= 0xfffff001U) {
      emit(0xd1000000U | ((0U - disp) << 10) | regs); // SUB Xd,Xd,#-disp
    } else if (disp) {
      emit(0x5280000aU | ((disp & 0xffff) << 5)); // MOVZ W10,low
      emit(0x72a0000aU | ((disp >> 16) << 5)); // MOVK W10,high,LSL #16
      emit(0x8b2ac000U | regs); // ADD Xd,Xd,W10,SXTW
    }
    if (operand.index != Operand::kNoIndex) {
      load(10, operand.index * 8);
      emit(0x8b0a0000U | (operand.scale_shift << 10) | regs); // ADD Xd,Xd,X10,LSL #shift
    }
    if (!long_mode_) emit(0x2a0003e0U | (reg << 16) | reg); // MOV Wd,Wd wraps the 32-bit offset.
  }
  void prepare_access(const Operand& operand, unsigned width, unsigned access = 0) {
    address(operand, 1);
    prepare_callback(width | access | (operand.stack ? kStackAccess : 0));
  }
  void prepare_callback(unsigned spec) {
    emit(0xaa1303e0); // MOV X0,X19
    emit(0x52800002U | (spec << 5)); // MOV W2,#access
  }
  void call(unsigned offset) {
    load(9, offset);
    emit(0xd63f0120); // BLR X9
    failed_access_[exits_++] = word_count_;
    emit(0); // Patched to CBZ W0 on failure.
  }
  void literal(unsigned reg, std::uint64_t value, unsigned width) {
    const auto wide = width == 8 ? 0x80000000U : 0;
    if (width == 1) value = std::uint8_t(value);
    else if (width == 2) value = std::uint16_t(value);
    else if (width == 4) value = std::uint32_t(value);
    if ((value | 0xffffU) == (width == 8 ? UINT64_MAX : UINT32_MAX)) {
      emit(0x12800000U | wide | (std::uint32_t(~value & 0xffffU) << 5) | reg); // MOVN
      return;
    }
    emit(0x52800000U | wide | (std::uint32_t(value & 0xffffU) << 5) | reg); // MOVZ
    for (unsigned part = 1; part * 2 < width; ++part) {
      const auto half = std::uint32_t(value >> (part * 16)) & 0xffffU;
      if (half) emit(0x72800000U | wide | (part << 21) | (half << 5) | reg); // MOVK
    }
  }
  void read_value(unsigned reg, const Operand& operand, unsigned width) {
    if (operand.immediate) literal(reg, operand.immediate_value, width);
    else load(reg, operand.reg * 8 + unsigned(operand.high_byte), width);
  }
  void read(const Operand& operand, unsigned width, const Instruction* previous_result = nullptr) {
    if (!operand.memory) {
      // A 32-bit register read must clear the upper bits if the retained
      // result came from a 64-bit write. Narrow reads still use the slot.
      if (previous_result && can_read_result(*previous_result, operand, width)) return;
      read_value(9, operand, width);
      return;
    }
    address(operand, 1);
    // Both the resident-page tag and the guarded callback use the final
    // linear address. A later WRMSR or SWAPGS can reuse the same native code.
    if (operand.segment_prefix) {
      load(10, operand.segment_prefix == 0x64 ? offsetof(Frame, fs_base) : offsetof(Frame, gs_base));
      emit(0x8b0a0021U); // ADD X1,X1,X10
    }
    if (inline_ram_reads_) {
      read_resident_or_callback(width, operand.stack);
      return;
    }
    prepare_callback(width | (operand.stack ? kStackAccess : 0));
    call(offsetof(Frame, read));
    load(9, offsetof(Frame, loaded), width);
  }

  void read_resident_or_callback(unsigned width, bool stack) {
    const auto guard_page = [&](unsigned slot) {
      const auto page = offsetof(Frame, resident) + slot;
      load(9, page + offsetof(ResidentReadPage, bytes));
      const auto no_page = word_count_;
      emit(0); // CBZ X9,miss
      load(10, page + offsetof(ResidentReadPage, linear));
      emit(0xcb0a002b); // SUB X11,X1,X10
      emit(0xf100017fU | ((kResidentReadPageBytes - width) << 10)); // CMP X11,#last
      const auto outside = word_count_;
      emit(0); // B.HI miss
      load(10, page + offsetof(ResidentReadPage, xor_base));
      return std::array{no_page, outside};
    };
    const auto set_miss_target = [&](const auto& checks, std::size_t target) {
      code_[checks[0]] = 0xb4000009U | (std::uint32_t(target - checks[0]) << 5);
      code_[checks[1]] = 0x54000008U | (std::uint32_t(target - checks[1]) << 5);
    };
    const auto recent_checks = guard_page(offsetof(ResidentReadPages, recent));
    const auto direct = word_count_;
    const auto load_op = width == 1 ? 0x38606800U : width == 2 ? 0x78606800U :
                         width == 4 ? 0xb8606800U : 0xf8606800U;
    emit(load_op | (11U << 16) | (9U << 5) | 9U); // LDR{B/H/W/X} 9,[X9,X11]
    // A packed Éter page and its per-offset basis both stay resident for
    // this read-only grant. Plain pages have no basis and skip the decode.
    emit(0xb400006a); // CBZ X10,+3 instructions
    emit(load_op | (11U << 16) | (10U << 5) | 10U); // LDR{B/H/W/X} 10,[X10,X11]
    emit(0xca0a0129); // EOR X9,X9,X10
    constexpr auto hits = offsetof(Frame, resident_read_hits);
    load(10, hits, 4);
    emit(0x1100054a); // ADD W10,W10,#1
    store(10, hits, 4);
    const auto done = word_count_;
    emit(0); // B done
    set_miss_target(recent_checks, word_count_);
    const auto previous_checks = guard_page(offsetof(ResidentReadPages, previous));
    emit(0x14000000U | (std::uint32_t(direct - word_count_) & 0x03ffffffU)); // B direct
    set_miss_target(previous_checks, word_count_);
    prepare_callback(width | (stack ? kStackAccess : 0));
    call(offsetof(Frame, read));
    load(9, offsetof(Frame, loaded), width);
    code_[done] = 0x14000000U | std::uint32_t(word_count_ - done);
  }
};

// Each vCPU owns its arena. The scheduler grants exclusive access to that
// vCPU from preparation through native execution and retirement. Publishers
// run only on the owner, outside generated code or chain callbacks. This
// also permits two consecutive blocks to share a page under strict W^X.
class CodeArena {
 public:
  // 16 MiB per vCPU gives 256 MiB of virtual address space for 16 vCPUs.
  // Only emitted code pages acquire physical backing.
  static constexpr std::size_t kDefaultBytes = 16 * 1024 * 1024;
  static constexpr std::size_t kProtectionStripeBytes = 64 * 1024;
#if defined(MUNDO_X_ETHER_CODE_ARENA_BYTES)
  static constexpr std::size_t kConfiguredBytes = MUNDO_X_ETHER_CODE_ARENA_BYTES;
#else
  static constexpr std::size_t kConfiguredBytes = kDefaultBytes;
#endif

  struct Allocation {
    void* entry = nullptr;
    std::uint64_t generation = 0;
  };

  explicit CodeArena(std::size_t bytes = kConfiguredBytes)
      : page_size_(static_cast<std::size_t>(getpagesize())),
        capacity_(round_up(std::max(bytes, page_size_), page_size_)),
        stripe_bytes_(std::max(kProtectionStripeBytes, page_size_)) {
    if (!capacity_ || capacity_ < bytes) throw CodeArenaError("Invalid ARM64 JIT code arena capacity");
    if (map_twice()) return;
    auto* mapping = mmap(nullptr, capacity_, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) throw CodeArenaError("ARM64 JIT code arena reservation failed");
    base_ = static_cast<char*>(mapping);
  }
  CodeArena(const CodeArena&) = delete;
  CodeArena& operator=(const CodeArena&) = delete;
  ~CodeArena() {
    munmap(base_, capacity_);
    if (writer_) munmap(writer_, capacity_);
  }
  // Two views of one memory file: code is written through a read/write view
  // and run from a read/execute view. Publishing a block is then a copy and
  // a cache flush, without the two mprotect calls (and the process-wide
  // memory-map lock they take from every other vCPU thread) per block.
  // Kernels or policies that refuse an executable view of a memory file keep
  // the protected single view below.
  bool dual_mapped() const noexcept { return writer_ != nullptr; }

  std::size_t bytes_used() const noexcept { return used_; }
  std::size_t capacity() const noexcept { return capacity_; }
  std::uint64_t flushes() const noexcept { return flushes_; }
  bool valid(std::uint64_t generation) const noexcept { return !error_ && generation == generation_; }
  // Predict optional multi-block publications without making any changes.
  // The returned cursor includes alignment and space skipped at stripe ends.
  std::optional<std::size_t> next_position(std::size_t cursor, std::size_t word_count) const noexcept {
    if (error_ || cursor > capacity_ || !fits_one_stripe(word_count)) return std::nullopt;
    const auto bytes = occupied_bytes(word_count);
    const auto stripe_remaining = stripe_bytes_ - cursor % stripe_bytes_;
    const auto skipped = bytes > stripe_remaining ? stripe_remaining : 0;
    if (skipped + bytes > capacity_ - cursor) return std::nullopt;
    return cursor + skipped + bytes;
  }

  Allocation publish(const std::uint32_t* words, std::size_t count, bool allow_flush) {
    if (error_) throw CodeArenaError(error_);
    if (!words || !fits_one_stripe(count))
      throw CodeArenaError("ARM64 JIT block exceeds a code arena protection stripe");
    const auto bytes = count * sizeof(*words);
    const auto occupied = occupied_bytes(count);
    auto end = next_position(used_, count);
    if (!end) {
      // Speculative branch optimizations must keep the owner's current block
      // alive. A required translation, on the other hand, flushes and retries.
      if (!allow_flush) return {};
      discard_code();
      if (error_) throw CodeArenaError(error_);
      ++flushes_;
      end = occupied;
    }

    const auto offset = *end - occupied;
    auto* start = base_ + offset;
    if (writer_) {
      std::memcpy(writer_ + offset, words, bytes);
      __builtin___clear_cache(start, start + bytes);
      used_ = *end;
      return {start, generation_};
    }
    // Change permissions only at fixed boundaries. Even if Linux does not
    // merge adjacent mappings, at most one RX VMA per stripe can remain.
    const auto stripe_start = offset / stripe_bytes_ * stripe_bytes_;
    auto* pages = base_ + stripe_start;
    const auto length = std::min(stripe_bytes_, capacity_ - stripe_start);
    if (mprotect(pages, length, PROT_READ | PROT_WRITE) != 0)
      reject("ARM64 JIT code arena could not make pages writable");
    std::memcpy(start, words, bytes);
    __builtin___clear_cache(start, start + bytes);
    if (mprotect(pages, length, PROT_READ | PROT_EXEC) != 0) {
      // A failed publication must never place a writable address in a handle.
      mprotect(pages, length, PROT_NONE);
      reject("ARM64 JIT code arena could not make pages executable");
    }
    used_ = *end;
    return {start, generation_};
  }

  void reset() noexcept {
    discard_code();
    flushes_ = 0;
  }

 private:
  static std::size_t occupied_bytes(std::size_t words) noexcept {
    return round_up(words * sizeof(std::uint32_t), 16);
  }

  bool fits_one_stripe(std::size_t count) const noexcept {
    return count && count <= std::min(capacity_, stripe_bytes_) / sizeof(std::uint32_t);
  }

  static std::size_t round_up(std::size_t bytes, std::size_t align) noexcept {
    return (bytes + align - 1) / align * align;
  }

  [[noreturn]] void reject(const char* operation) {
    error_ = operation;
    throw CodeArenaError(error_);
  }

  // Android apps get shared memory from ASharedMemory_create (API 26),
  // looked up at run time so no extra library is linked; Linux uses memfd.
  static int shared_memory_file(std::size_t bytes) noexcept {
#if defined(__ANDROID__)
    using Create = int (*)(const char*, std::size_t);
    auto create = reinterpret_cast<Create>(dlsym(RTLD_DEFAULT, "ASharedMemory_create"));
    if (!create) {
      if (void* library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL))
        create = reinterpret_cast<Create>(dlsym(library, "ASharedMemory_create"));
    }
    if (create) {
      const int fd = create("mundo-x-jit", bytes);
      if (fd >= 0) return fd;
    }
#endif
#if defined(SYS_memfd_create)
    const int fd = int(syscall(SYS_memfd_create, "mundo-x-jit", 1U /* MFD_CLOEXEC */));
    if (fd < 0) return -1;
    if (ftruncate(fd, off_t(bytes)) == 0) return fd;
    close(fd);
#endif
    (void)bytes;
    return -1;
  }

  bool map_twice() noexcept {
    const int fd = shared_memory_file(capacity_);
    if (fd < 0) return false;
    void* runner = mmap(nullptr, capacity_, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    void* writer = runner == MAP_FAILED ? MAP_FAILED :
        mmap(nullptr, capacity_, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (runner == MAP_FAILED || writer == MAP_FAILED) {
      if (runner != MAP_FAILED) munmap(runner, capacity_);
      return false;
    }
    base_ = static_cast<char*>(runner);
    writer_ = static_cast<char*>(writer);
    return true;
  }

  void discard_code() noexcept {
    if (!used_ || error_) return;
    ++generation_;
    const auto length = std::min(capacity_, round_up(used_, stripe_bytes_));
    if (writer_) {
      // Release the old generation; a stale entry would find zero words
      // (UDF #0) instead of old code. Handles are checked by generation.
      if (madvise(writer_, length, MADV_REMOVE) != 0) {
        std::memset(writer_, 0, length);
        __builtin___clear_cache(base_, base_ + length);
      }
      used_ = 0;
      return;
    }
    if (mprotect(base_, length, PROT_NONE) != 0) {
      error_ = "ARM64 JIT code arena could not invalidate its old generation";
      return;
    }
    madvise(base_, length, MADV_DONTNEED);
    used_ = 0;
  }

  const std::size_t page_size_, capacity_, stripe_bytes_;
  char* base_ = nullptr;
  char* writer_ = nullptr;
  const char* error_ = nullptr;
  std::size_t used_ = 0;
  std::uint64_t generation_ = 1, flushes_ = 0;
};

class NativeCode {
 public:
  using Run = unsigned (*)(Frame*);
  NativeCode() = default;
  NativeCode(const NativeCode&) = delete;
  NativeCode& operator=(const NativeCode&) = delete;
  NativeCode& operator=(NativeCode&& other) noexcept {
    if (this != &other) {
      arena_ = std::exchange(other.arena_, nullptr);
      allocation_ = std::exchange(other.allocation_, {});
    }
    return *this;
  }

  bool build(CodeArena& arena, const Block& block, bool use_resident_reads = true) {
    return build_block(arena, block, use_resident_reads) != 0;
  }
  unsigned build_block(CodeArena& arena, const Block& block, bool use_resident_reads) {
    const Emitter emitter(block, use_resident_reads);
    return build(arena, emitter) ? unsigned(emitter.words().size() * sizeof(std::uint32_t)) : 0;
  }

  bool build(CodeArena& arena, const Emitter& emitter, bool allow_flush = true) {
    const auto words = emitter.words();
    return build(arena, words.data(), words.size(), allow_flush);
  }

  bool build(CodeArena& arena, const std::uint32_t* words, std::size_t count, bool allow_flush) {
    const auto allocation = arena.publish(words, count, allow_flush);
    if (!allocation.entry) return false;
    arena_ = &arena;
    allocation_ = allocation;
    return true;
  }

  explicit operator bool() const noexcept { return arena_ && arena_->valid(allocation_.generation); }
  const void* entry_point() const noexcept { return *this ? allocation_.entry : nullptr; }
  unsigned run(Frame& frame) const {
    return *this ? reinterpret_cast<Run>(allocation_.entry)(&frame) : 0;
  }
  void clear() noexcept {
    arena_ = nullptr;
    allocation_ = {};
  }

 private:
  const CodeArena* arena_ = nullptr;
  CodeArena::Allocation allocation_{};
};

struct Cache {
  struct History : retirement::BlockTotals {
    GenerationHistogram generations;
  };
  // A negative lookup needs identity and validation bytes, not sixteen decoded
  // instructions. Keep decoded payloads separate from the stable Entry slots.
  // The counter belongs to this non-movable Cache and outlives all its sets.
  struct DecodedBlock {
    Block block;
    // Keep frequently used decisions together at the prefetched end of
    // the block. They depend on the decoding, never on the data in RAM.
    std::unique_ptr<const Substitution> substitution;
    std::unique_ptr<const BooleanProjection> boolean;
    bool can_reuse=false, native_condition=false;
    bool link_register=false,link_memory=false,stages=false;
    bool branch=false,falls_through=false;
    Block::BranchFusion fusion=Block::BranchFusion::None;
    // The law of the block, compiled once when the block is translated, if
    // the composer found how its places evolve. Never changed afterwards:
    // workers resolve with it concurrently.
    std::unique_ptr<const mundo_x::laplace::Plan> plan;
    // A loop that keeps arriving with too few rounds for its law to be worth
    // resolving is asked less and less often. A guess about cost only: what
    // is not asked runs as translated code, as it always did.
    mutable std::atomic<std::uint8_t> law_wait{0}, law_backoff{0};
    std::size_t* live;
    History* archived;
    std::array<std::uint8_t,retirement::size> histogram{};
    std::uint64_t committed_rounds = 0, closed_rounds = 0;
    // Keep the cold description of register masks out of the hot
    // substitution / chain decision cache line.
    Terminal terminal{};
    bool complete_law = false;
    retirement::NativeLawScope law_scope = retirement::NativeLawScope::ComposerDisabled;
    std::uint8_t memory_family_mask = 0;
    std::uint8_t non_loop_instructions = 0, flag_writers = 0;
    std::uint64_t generation_extra_rounds = 0, generation_archived_rounds = 0, generation_compile_ns = 0;
    unsigned generation_code_bytes = 0;
    bool generation_joint = false;

    void archive() noexcept {
      if (!committed_rounds) return;
      generation_archived_rounds += committed_rounds;
      // All steps that had an exact closed answer also had a proven law.
      // Old register countdowns and compare projections are included.
      for (unsigned i = 0; i < histogram.size(); ++i) {
        const auto retired = histogram[i] * committed_rounds;
        const auto closed = histogram[i] * closed_rounds;
        archived->retired[i] += retired;
        archived->closed[i] += closed;
        archived->governed[i] += closed;
        archived->expressed[i] += complete_law ? retired : closed;
      }
      const auto not_projected = committed_rounds - closed_rounds;
      for (unsigned f = 0; f < retirement::closure_families.size(); ++f)
        archived->native_law.unprojected[f][unsigned(law_scope)] +=
            histogram[unsigned(retirement::closure_families[f])] * not_projected;
      archived->contexts.non_loop += non_loop_instructions * committed_rounds;
      archived->contexts.flags += flag_writers * committed_rounds;
      committed_rounds = closed_rounds = 0;
    }
    void describe(const Block& value) noexcept {
      fusion=value.branch_fusion();
      link_register=value.chainable();
      link_memory=value.memory_chainable();
      stages=value.count && value.stages_ram();
      const auto kind=value.count?value.instructions[value.count-1].kind:Instruction::Unsupported;
      branch=kind==Instruction::Conditional || kind==Instruction::Jump || kind==Instruction::Call;
      falls_through=kind!=Instruction::Jump && kind!=Instruction::Call && kind!=Instruction::Return;
      native_condition=value.uses_arm_condition();
      histogram.fill(0);
      complete_law=false;
      memory_family_mask=0;
      flag_writers = 0;
      for (unsigned i = 0; i < value.count; ++i) {
        const auto& op = value.instructions[i];
        ++histogram[unsigned(instruction_family(op.kind, op.opcode))];
        flag_writers += op.definitely_writes_flags();
      }
    }
    void snapshot_generation(GenerationHistogram& totals) const noexcept {
      if (!generation_code_bytes) return;
      const auto rounds = generation_archived_rounds + committed_rounds;
      totals.record(rounds - generation_extra_rounds, rounds * block.count, generation_code_bytes,
                    generation_compile_ns, generation_joint);
    }
    void finish_generation() noexcept {
      if (!generation_code_bytes) return;
      snapshot_generation(archived->generations);
      archive();
      generation_code_bytes = 0;
      generation_archived_rounds = generation_extra_rounds = 0;
    }
    void start_generation(unsigned bytes, std::uint64_t ns, bool joint = false) noexcept {
      // Arena wrap invalidates all handles at once; re-emission closes the
      // previous generation even when these same decoded bytes survive.
      finish_generation();
      generation_code_bytes = bytes;
      generation_compile_ns = ns;
      generation_joint = joint;
    }
    DecodedBlock(const Block& decoded, std::size_t& count, History& history) noexcept
        : block(decoded), live(&count), archived(&history) { ++*live; describe(decoded); }
    DecodedBlock(const DecodedBlock&) = delete;
    DecodedBlock& operator=(const DecodedBlock&) = delete;
    ~DecodedBlock() { finish_generation(); archive(); --*live; }
  };
  struct Entry {
    std::uint64_t rip = 0, physical = 0, cr3 = 0;
    std::uint64_t last_used = 0;
    // Governor interval of the latest dispatch, chain or admission. See
    // Cache::trim_cold().
    std::uint64_t used_epoch = 0;
    std::uint64_t code_version = 0;
    unsigned cpl = 0, checked_bytes = 0;
    bool occupied = false, joint_checked = false, long_mode = true;
    retirement::ScalarFallback rejection = retirement::ScalarFallback::ChangedEvidence;
    std::array<std::uint8_t, Block::kMaxBytes> bytes{};
    std::unique_ptr<DecodedBlock> decoded;
    NativeCode code;
    RegisterStateVector state_vector;
    std::array<Entry*, 2> links{};

    bool has_block() const noexcept { return bool(decoded); }
    const Block& block() const noexcept { return decoded->block; }

    // A countdown with fewer rounds left than a law is worth: nothing to compose.
    bool countdown_is_short(const std::uint64_t* registers) const noexcept {
      if (state_vector.counter == RegisterStateVector::kRegisters ||
          state_vector.compare_register != RegisterStateVector::kRegisters) return false;
      const auto& last = block().instructions[block().count - 2];
      const auto left = last.width == 4 ? std::uint64_t(std::uint32_t(registers[state_vector.counter]))
                                        : registers[state_vector.counter];
      return left && left < RegisterStateVector::kMinRounds;
    }
    unsigned run_state_vector(Frame& frame, unsigned limit, unsigned staged_rounds = 0) const noexcept {
      if (!decoded) return 0;
      auto* const registers = frame.guest_regs;
      if (state_vector.compare_register != RegisterStateVector::kRegisters) {
        const auto rounds = state_vector.project_compare(registers, limit, frame.left, frame.right);
        if (!rounds) return 0;
        // Use the final CMP operands in normal x86 retirement. This block
        // updates only these two registers and the flags overwritten by CMP.
        registers[state_vector.compare_register] = frame.left;
        registers[state_vector.counter] = frame.right;
        frame.loop_remaining = limit - rounds;
        frame.state_vector_rounds += rounds - 1;
        return frame.left > frame.right ? 2U : 1U;
      }

      RegisterStateVector::Registers tail;
      // Laplace 11. The composed law of the block: any affine or binary
      // recurrence with a solvable exit. By default it is asked for what the
      // two older laws do not cover, and not when they only lacked rounds.
      bool composed = false,bit_answer=false;
      unsigned answered = 0;
      const auto compose = [&] {
        if (!frame.law_composer || !decoded->plan || limit < RegisterStateVector::kMinRounds ||
            countdown_is_short(registers)) return;
        if (const auto wait = decoded->law_wait.load(std::memory_order_relaxed)) {
          decoded->law_wait.store(std::uint8_t(wait - 1), std::memory_order_relaxed);
          return;
        }
        std::copy_n(registers, tail.size(), tail.begin());
        auto cause = mundo_x::laplace::Plan::Decline::None;
        unsigned short_exit = 0;
        if(frame.bit_enabled && decoded->plan->bit_places()) {
          ++frame.bit_trials;
          answered=mundo_x::laplace::BitInduction::resolve(*decoded->plan,tail,limit,RegisterStateVector::kMinRounds);
          bit_answer=answered!=0;
        }
        if(!answered)answered = ether_laws::resolve_registers(*decoded->plan, registers, tail, limit,
                                                 RegisterStateVector::kMinRounds, &cause, 1, &short_exit);
        composed = answered != 0;
        if (composed) {
          decoded->law_backoff.store(0, std::memory_order_relaxed);
          return;
        }
        frame.recorded_decline=true;
        auto& declined = frame.composer_declined[std::size_t(cause)];
        if (declined != 255) {
          if (short_exit) {
            if (!declined) frame.staged_before_short_exit = staged_rounds;
            ++frame.short_guest_exits[short_exit];
          }
          ++declined;
        }
        if (cause == mundo_x::laplace::Plan::Decline::FewRounds || cause == mundo_x::laplace::Plan::Decline::NotWorth) {
          const auto backoff = decoded->law_backoff.load(std::memory_order_relaxed);
          const auto next = std::uint8_t(std::min(2U * backoff + 1U, 255U));
          decoded->law_backoff.store(next, std::memory_order_relaxed);
          decoded->law_wait.store(next, std::memory_order_relaxed);
        }
      };
      bool quantum=false;
      ReversibleLoop::Exit quantum_exit;
      unsigned peak=0,graphs=0;
      if(frame.quantum_enabled && limit>=8 && block().register_only) {
        ReversibleLoop circuit;
        if(circuit.compile(block())) {
          quantum_x86::Stats staged;
          answered=circuit.project(registers,limit,tail,&staged);
          quantum=composed=answered!=0;
          if(quantum)quantum_exit=circuit.expected_exit(tail);
          peak=unsigned(staged.peak_qubits);
          graphs=unsigned(staged.graphs);
        }
      }
      if (!answered && frame.composer_first) compose();
      if (!answered) {
        // A countdown, or a loop that counts to a bound (Laplace 10).
        auto why = RegisterStateVector::ExitDecline::None;
        answered = !state_vector.compare_exit ? state_vector.project_tail(block(), registers, limit, tail)
            : frame.evolution_law ? state_vector.project_exit(block(), registers, limit, tail,
                                                              RegisterStateVector::kMinRounds, &why) : 0U;
        frame.evolution_few_rounds += why == RegisterStateVector::ExitDecline::FewRounds;
        frame.evolution_not_fixed += why == RegisterStateVector::ExitDecline::NotFixedStep;
        if (!answered && !frame.composer_first && why != RegisterStateVector::ExitDecline::FewRounds) compose();
      }
      if (!answered) return 0;

      const auto previous_remaining = frame.loop_remaining;
      frame.guest_regs = tail.data();
      frame.loop_remaining = 1;
      const auto outcome = code.run(frame);
      frame.guest_regs = registers;
      // The last round is the translated code's own. A countdown must agree
      // with its counter; a compare decides for itself whether the loop goes on.
      const bool agreed = quantum ? quantum_exit.agrees(tail,outcome)
          : state_vector.compare_exit || composed ? outcome == 1U || outcome == 2U
          : outcome == (tail[state_vector.counter] ? 2U : 1U);
      if (!agreed || frame.loop_remaining) {
        frame.loop_remaining = previous_remaining;
        return 0;
      }
      std::copy(tail.begin(), tail.end(), registers);
      frame.loop_remaining = limit - answered;
      frame.state_vector_rounds += answered - 1;
      if (composed) {
        frame.composed_rounds += answered - 1;
        if(quantum) {
          frame.quantum_peak=std::max(frame.quantum_peak,peak);
          frame.quantum_graphs+=graphs;
          frame.quantum_rounds+=answered-1;
        } else if(bit_answer) {frame.bit_rounds+=answered-1;++frame.bit_answers;}
        else if (decoded->plan->uses_binary_doubling()) frame.binary_doubling_rounds += answered - 1;
      } else if (state_vector.compare_exit) frame.evolution_rounds += answered - 1;
      return outcome;
    }

    void invalidate(std::uint64_t address) noexcept {
      // Reuse an existing positive payload when the same slot is decoded
      // again. A new negative result releases it in remember_decoded().
      // This avoids a heap allocation on every mapping/code invalidation.
      if (decoded) decoded->finish_generation();
      code.clear();
      checked_bytes = 0;
      code_version = 0;
      joint_checked = false;
      links = {};
      rip = address;
      occupied = true;
    }

    void clear() noexcept {
      code.clear();
      checked_bytes = 0;
      code_version = 0;
      occupied = false;
      joint_checked = false;
      links = {};
      decoded.reset();
    }
  };
  static constexpr std::uint64_t kLogicalBytes = std::uint64_t{1} << 48;
  static constexpr std::size_t kSets = kTranslationCacheSets;
  static constexpr std::size_t kWays = kTranslationCacheWays;
  struct Set {
    std::array<Entry, kWays> entries;
    std::array<Entry, kWays> probes;
    std::size_t next_probe = 0;
  };
  struct Lookup { Entry& entry; bool pending; std::uint64_t reuse_distance; };
  explicit Cache(std::uint64_t logical_bytes, std::size_t arena_bytes = CodeArena::kConfiguredBytes)
      : logical_bytes_(logical_bytes), code_arena_(arena_bytes) {
    auto* mapping = mmap(nullptr, kMetadataBytes, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) throw CodeArenaError("ARM64 JIT cache metadata reservation failed");
    metadata_ = static_cast<std::byte*>(mapping);
  }
  Cache(const Cache&) = delete;
  Cache& operator=(const Cache&) = delete;
  ~Cache() {
    destroy_sets();
    munmap(metadata_, kMetadataBytes);
  }
  std::uint64_t logical_bytes() const noexcept { return logical_bytes_; }
  unsigned allocated_sets() const noexcept { return allocated_sets_; }
  unsigned metadata_mappings() const noexcept { return 1; }
  std::size_t decoded_payloads() const noexcept { return decoded_payloads_; }
  std::size_t decoded_payload_bytes() const noexcept { return decoded_payloads_ * sizeof(DecodedBlock); }
  std::size_t header_bytes() const noexcept { return sizeof(Cache) + allocated_sets_ * sizeof(Set); }
  std::size_t metadata_bytes() const noexcept { return header_bytes() + decoded_payload_bytes(); }
  // The 111 AArch64 LP64 cache header, set and positive payload sizes. The
  // governor must see the same pressure after adding diagnostic counters.
  std::size_t governor_bytes() const noexcept { return 66288 + allocated_sets_ * 1680ULL + decoded_payloads_ * 1816ULL; }
  CodeArena& code_arena() noexcept { return code_arena_; }
  const CodeArena& code_arena() const noexcept { return code_arena_; }
  const Set* find_set(std::uint64_t rip) const noexcept { return sets_[set_index(rip)]; }
  // The resident entry for rip, if any: the same slot a scan of its set's
  // entries finds. A hint answers without touching the rest of the set.
  const Entry* find_resident(std::uint64_t rip) const noexcept {
    const auto& hint = hints_[hint_index(rip)];
    if (hint.entry && hint.rip == rip && hint.entry->occupied && hint.entry->rip == rip)
      return hint.probe ? nullptr : hint.entry;  // a rip held by a probe has no entry
    const auto* set = sets_[set_index(rip)];
    if (!set) return nullptr;
    for (const auto& entry : set->entries)
      if (entry.occupied && entry.rip == rip) return &entry;
    return nullptr;
  }

  // Read only at a stopped diagnostic snapshot. Regular step counters are
  // independent of the number of blocks in the translation cache.
  retirement::BlockTotals family_totals() noexcept {
    // allocate_set constructs the live sets contiguously in the metadata mapping.
    for (unsigned i = 0; i < allocated_sets_; ++i) {
      auto* set = std::launder(reinterpret_cast<Set*>(metadata_ + i * sizeof(Set)));
      for (auto* group : {&set->entries, &set->probes})
        for (auto& entry : *group)
          if (entry.decoded) entry.decoded->archive();
    }
    return history_;
  }
  void reset_family_history() noexcept { history_ = {}; }

  // Called on the owning vCPU or while all vCPUs are stopped. Stale handles
  // still awaiting replacement retain their full observation in the payload.
  GenerationHistogram generation_totals() const noexcept {
    auto result = history_.generations;
    for (unsigned i = 0; i < allocated_sets_; ++i) {
      const auto* set = std::launder(reinterpret_cast<const Set*>(metadata_ + i * sizeof(Set)));
      for (const auto* group : {&set->entries, &set->probes})
        for (const auto& entry : *group)
          if (entry.decoded) entry.decoded->snapshot_generation(result);
    }
    return result;
  }
  // A multi-path replacement can terminate after publishing just one path.
  // Until the batch is installed every successful publication has zero uses.
  void note_joint_publication(unsigned bytes, std::uint64_t ns) noexcept {
    auto& h = history_.generations;
    ++h.joint_generations;
    h.joint_compile_ns += ns;
    h.record(0, 0, bytes, ns, true);
  }
  void install_joint_generation(DecodedBlock& decoded, unsigned bytes, std::uint64_t ns) noexcept {
    for (auto* zero : {&history_.generations.bins[0], &history_.generations.joint_bins[0]}) {
      --zero->generations;
      zero->code_bytes -= bytes;
      zero->compile_ns -= ns;
    }
    decoded.start_generation(bytes, ns, true);
  }

  void remember_decoded(Entry& entry, const Block& block) {
    if (block.can_translate()) {
      // Allocate before publishing validation state. If allocation fails, the
      // caller retains checked_bytes == 0 and takes the existing scalar path.
      if (entry.decoded) {
        entry.decoded->finish_generation();
        entry.decoded->archive();
        entry.decoded->block = block;
        entry.decoded->describe(block);
      }
      else entry.decoded = std::make_unique<DecodedBlock>(block, decoded_payloads_, history_);
      // Count the local block shape, regardless of whether it was eligible
      // for a repeated native dispatch. A larger loop can contain this block.
      const bool back_edge = block.ends_in_back_edge(entry.rip);
      entry.decoded->non_loop_instructions = back_edge ? 0 : block.count;
      entry.state_vector = RegisterStateVector::build(block);
      entry.decoded->plan.reset();
      entry.decoded->substitution.reset();
      if(compose_laws_ && block.register_only && !block.repeats && block.count>=3) {
        Substitution law;
        if(law.compile(block))entry.decoded->substitution.reset(new (std::nothrow) Substitution(law));
      }
      entry.decoded->boolean.reset();
      if(compose_laws_ && !entry.decoded->substitution && !block.repeats && block.count>=3 && !block.writes) {
        BooleanProjection law;
        if(law.compile(block))entry.decoded->boolean.reset(new(std::nothrow) BooleanProjection(law));
      }
      entry.decoded->terminal={};
      entry.decoded->can_reuse=compose_laws_ && !entry.decoded->substitution && !entry.decoded->boolean &&
          entry.decoded->terminal.infer(block);
      entry.decoded->law_wait.store(0, std::memory_order_relaxed);
      entry.decoded->law_backoff.store(0, std::memory_order_relaxed);
      const auto& last = block.instructions[block.count - 1];
      if (compose_laws_ && block.long_mode && !block.register_only && block.target == entry.rip &&
          (last.kind == Instruction::Conditional || last.kind == Instruction::Jump))
        entry.decoded->memory_family_mask = ether_laws::memory_family_mask(ether_laws::block_law(block));
      using Scope = retirement::NativeLawScope;
      if (!compose_laws_) entry.decoded->law_scope = Scope::ComposerDisabled;
      else if (!block.long_mode) entry.decoded->law_scope = Scope::OutsideLongMode;
      else if (!back_edge || block.target != entry.rip)
        entry.decoded->law_scope = Scope::NoSelfBackedge;
      else if (!block.register_only) entry.decoded->law_scope = Scope::UsesMemory;
      else entry.decoded->law_scope = Scope::NotRepeatable;
      if (compose_laws_ && block.repeats && block.register_only && block.long_mode) {
        // Compose the law of the block from the laws of its instructions,
        // once. A block whose law has no closed resolution keeps none.
        auto law = ether_laws::block_law(block);
        entry.decoded->complete_law = law.complete && !law.graph.exhausted();
        auto plan = mundo_x::laplace::Plan::compile(law);
        using Reject = mundo_x::laplace::Plan::Reject;
        constexpr std::array<Scope, unsigned(Reject::Count)> scope_for_plan{
            Scope::ResolvablePlan, Scope::Incomplete, Scope::NoBranch, Scope::Memory, Scope::Effects,
            Scope::Untracked, Scope::NoDomain, Scope::NoExit, Scope::TooLarge, Scope::MemoryCarried, Scope::MemoryExit};
        static_assert(unsigned(Reject::Count) == 11);
        entry.decoded->law_scope = scope_for_plan[unsigned(plan.reject())];
        ++law_stats_.compiled;
        ++law_stats_.rejected[std::size_t(plan.reject())];
        if (plan.resolvable())
          entry.decoded->plan = std::make_unique<const mundo_x::laplace::Plan>(std::move(plan));
      }
    } else {
      using Reason = retirement::ScalarFallback;
      if (block.count == 0)
        entry.rejection = block.rejected ? Reason::UnreadForm : Reason::DispatchBoundary;
      else
        entry.rejection = block.rejected ? Reason::RejectedSuffix : Reason::SingleInstruction;
      entry.decoded.reset();
      entry.state_vector = {};
    }
    entry.long_mode = block.long_mode;
  }

  // Laplace 11: laws composed for translated loops, and why some have no closed resolution.
  struct LawStats {
    std::uint64_t compiled = 0;
    std::array<std::uint64_t, std::size_t(mundo_x::laplace::Plan::Reject::Count)> rejected{};
  };
  const LawStats& law_stats() const noexcept { return law_stats_; }
  void set_compose_laws(bool enabled) noexcept { compose_laws_ = enabled; }

  Entry* find_compiled(std::uint64_t rip) noexcept {
    auto* entry = const_cast<Entry*>(find_resident(rip));
    return entry && entry->code ? entry : nullptr;
  }

  // The slot a hint names for rip, entry or probe, without scanning a set.
  const Entry* find_hinted(std::uint64_t rip) const noexcept {
    const auto& hint = hints_[hint_index(rip)];
    return hint.entry && hint.rip == rip && hint.entry->occupied && hint.entry->rip == rip ? hint.entry : nullptr;
  }

  void touch(Entry& entry) noexcept {
    entry.last_used = ++clocks_[set_index(entry.rip)];
    entry.used_epoch = epoch_;
  }

  std::optional<Lookup> lookup(std::uint64_t rip) noexcept {
    const auto index = set_index(rip);
    auto& hint = hints_[hint_index(rip)];
    // A resident entry seen before: the slot the scan below would find first
    // (a set holds a rip in at most one entry), without reading the others.
    if (hint.entry && hint.rip == rip && hint.entry->occupied && hint.entry->rip == rip) {
      auto& item = *hint.entry;
      const auto now = ++clocks_[index];
      const auto distance = hint.probe ? now - item.last_used : 0;
      item.last_used = now;
      item.used_epoch = epoch_;
      return Lookup{item, hint.probe, distance};
    }
    auto*& storage = sets_[index];
    if (!storage) storage = allocate_set();
    auto& set = *storage;
    const auto now = ++clocks_[index];
    for (auto& item : set.entries) {
      if (item.occupied && item.rip == rip) {
        item.last_used = now;
        item.used_epoch = epoch_;
        hint = {rip, &item, false};
        return Lookup{item, false, 0};
      }
    }
    for (auto& item : set.probes) {
      if (item.occupied && item.rip == rip) {
        const auto distance = now - item.last_used;
        item.last_used = now;
        item.used_epoch = epoch_;
        hint = {rip, &item, true};
        return Lookup{item, true, distance};
      }
    }
    auto& probe = set.probes[set.next_probe];
    set.next_probe = (set.next_probe + 1) % kWays;
    probe.invalidate(rip);
    probe.last_used = now;
    probe.used_epoch = epoch_;
    hint = {rip, &probe, true};
    return Lookup{probe, true, 0};
  }

  Entry* admission_slot(const Lookup& lookup) noexcept {
    auto& set = *sets_[set_index(lookup.entry.rip)];
    auto* victim = &set.entries.front();
    for (auto& item : set.entries) {
      if (!item.code) return &item;
      if (item.last_used < victim->last_used) victim = &item;
    }
    // Admit a colliding block only when its observed reuse is at least as
    // frequent as a resident block's. As the old block ages, the new one can enter.
    return lookup.reuse_distance && lookup.reuse_distance <= clocks_[set_index(lookup.entry.rip)] - victim->last_used
        ? victim : nullptr;
  }

  void admit(Entry& probe, Entry& slot) noexcept {
    const auto index = set_index(probe.rip);
    slot = std::move(probe);
    slot.last_used = clocks_[index];
    slot.used_epoch = epoch_;
    probe.clear();
  }

  // The board's governor calls these between dispatches only, when no block
  // runs and no worker holds an entry. age() closes one governor interval.
  // trim_cold() drops every entry and probe that no lookup, chain or
  // admission used since the previous interval closed, then closes the
  // current one. Hot blocks keep their code and decoded metadata; a dropped
  // block is decoded and compiled again on its next dispatch, exactly as
  // after an eviction. Chain links validate identity before use, so a link to
  // a dropped slot is simply looked up again.
  void age() noexcept { ++epoch_; }
  std::size_t trim_cold() noexcept {
    const auto before = metadata_bytes();
    for (auto* set : sets_) {
      if (!set) continue;
      for (auto* group : {&set->entries, &set->probes})
        for (auto& item : *group)
          if (item.occupied && item.used_epoch != epoch_) item.clear();
    }
    age();
    return before - std::min(before, metadata_bytes());
  }
  void clear() noexcept {
    const auto touched = allocated_sets_ * sizeof(Set);
    destroy_sets();
    if (touched) madvise(metadata_, touched, MADV_DONTNEED);
    code_arena_.reset();
  }

 private:
  static constexpr std::size_t kMetadataBytes = kSets * sizeof(Set);

  Set* allocate_set() noexcept {
    // Reserve address space once. Only lookups that materialize a set touch
    // its pages. No later allocation can fail just because the VMA table fills.
    return ::new (metadata_ + allocated_sets_++ * sizeof(Set)) Set{};
  }

  void destroy_sets() noexcept {
    hints_.fill({});
    clocks_.fill(0);
    for (auto*& set : sets_) {
      if (set) std::destroy_at(std::exchange(set, nullptr));
    }
    allocated_sets_ = 0;
  }

  std::size_t set_index(std::uint64_t rip) const noexcept {
    return translation_cache_set_index(rip, logical_bytes_);
  }

  std::array<Set*, kSets> sets_{};
  // Each set's use clock, beside the set table rather than inside the set:
  // a hit through a hint then reads only the hint and the entry it names.
  std::array<std::uint64_t, kSets> clocks_{};
  // Direct-mapped hints to the slot holding a rip: an entry, or a probe
  // (where a declined block stays). A hint is only a pointer to check: the
  // slot must still be occupied by the same rip. A set holds a rip in at most
  // one slot (admission moves a probe into an entry and clears the probe).
  static constexpr std::size_t kHints = 4096;
  struct Hint { std::uint64_t rip = 0; Entry* entry = nullptr; bool probe = false; };
  std::array<Hint, kHints> hints_{};
  static std::size_t hint_index(std::uint64_t rip) noexcept {
    return std::size_t(rip ^ (rip >> 12) ^ (rip >> 24)) & (kHints - 1);
  }
  std::byte* metadata_;
  unsigned allocated_sets_ = 0;
  History history_{};
  std::size_t decoded_payloads_ = 0;
  LawStats law_stats_;
  bool compose_laws_ = false;  // the processor that owns the cache says so
  std::uint64_t epoch_ = 1;
  const std::uint64_t logical_bytes_;
  CodeArena code_arena_;
};
static_assert(std::is_nothrow_default_constructible_v<Cache::Set>);
#endif

}  // namespace cosmic_pc::ether_arm64
