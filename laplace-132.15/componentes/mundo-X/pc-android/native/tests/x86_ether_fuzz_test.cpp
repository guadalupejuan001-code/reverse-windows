// Differential fuzzer for the translated and batched execution paths.
//
// Random x86-64 programs (straight code, forward branches, counted and nested
// loops, loads, stores and read-modify-write memory operands, SSE2 integer
// operations, flag readers) run once instruction by instruction through
// Cpu::step, which is the reference, and then through PcMachine::run with what
// production enables on this host: ARM64 Ether blocks with chaining and loop
// projection, Ether-next, the interpreter's loop batches, Laplace in Act mode
// and the joint branch preparation. Each program also runs while the caller
// holds a bus lock, the path a threaded board takes (private frames and
// off-bus RAM views). Registers, flags, RIP, XMM, MXCSR, the data window and
// the retired-instruction count must all be identical.
//
// On a host without ARM64 blocks the same programs still check the portable
// batches. A mismatch is reduced to a minimal program and printed as bytes.
#include <pc_machine.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

constexpr std::uint64_t kData = 0x100000, kDataBytes = 0x2000, kCode = 0x180000;
constexpr std::uint64_t kBaseA = 0x100800, kBaseB = 0x101000, kBaseC = 0x101800, kStack = 0x101f00;
constexpr std::uint32_t kArith = Cpu::CF | Cpu::PF | Cpu::AF | Cpu::ZF | Cpu::SF | Cpu::OF;
enum Reg : unsigned { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
// RBX, RBP and R12 point into the data window, R13 is a small index and RSP
// the stack; the program never writes them except through balanced PUSH/POP.
constexpr std::array<unsigned, 11> kFree{RAX, RCX, RDX, RSI, RDI, R8, R9, R10, R11, R14, R15};
constexpr std::array<unsigned, 3> kBases{RBX, RBP, R12};
constexpr const char* kRegNames[16]{"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi",
                                    "r8","r9","r10","r11","r12","r13","r14","r15"};

struct Rng {
  std::uint64_t s;
  std::uint64_t next() {
    s += 0x9e3779b97f4a7c15ULL;
    auto z = s;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  unsigned below(unsigned n) { return unsigned(next() % n); }
  bool chance(unsigned percent) { return below(100) < percent; }
};

std::uint64_t interesting(Rng& r) {
  static constexpr std::uint64_t table[]{0, 1, 2, 7, 0x1f, 0x20, 0x3f, 0x40, 0x7f, 0x80, 0xff, 0x100, 0x7fff,
      0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000ULL, 0x7fffffffffffffffULL,
      0x8000000000000000ULL, 0xffffffffffffffffULL, 0xffffffff80000000ULL};
  switch (r.below(5)) {
    case 0: return table[r.below(sizeof(table) / sizeof(table[0]))];
    case 1: return r.next() & 0xff;
    case 2: return r.next() >> r.below(64);
    default: return r.next();
  }
}

// ---------------------------------------------------------------- encoding

struct Mem {
  unsigned base = RBX, index = 4, scale = 0;  // index 4: none
  std::int32_t disp = 0;
  bool rip = false;
  std::uint64_t rip_target = 0;
};

struct Insn {
  std::vector<std::uint8_t> prefixes;
  bool w = false, rex_force = false;
  std::vector<std::uint8_t> opcode;
  bool modrm = false, memory = false;
  unsigned reg = 0, rm = 0;
  Mem mem;
  std::vector<std::uint8_t> imm;

  // `at` is the address of the first byte, for RIP-relative operands.
  std::vector<std::uint8_t> encode(std::uint64_t at) const {
    std::vector<std::uint8_t> out = prefixes;
    const bool sib = memory && !mem.rip && ((mem.base & 7) == 4 || mem.index != 4);
    const unsigned r = (reg >> 3) & 1, x = sib ? (mem.index >> 3) & 1 : 0;
    const unsigned b = memory ? (mem.rip ? 0 : (mem.base >> 3) & 1) : (rm >> 3) & 1;
    const unsigned rex = 0x40 | (w ? 8 : 0) | (r << 2) | (x << 1) | b;
    if (rex != 0x40 || rex_force) out.push_back(std::uint8_t(rex));
    out.insert(out.end(), opcode.begin(), opcode.end());
    if (!modrm) { out.insert(out.end(), imm.begin(), imm.end()); return out; }
    if (!memory) {
      out.push_back(std::uint8_t(0xc0 | ((reg & 7) << 3) | (rm & 7)));
      out.insert(out.end(), imm.begin(), imm.end());
      return out;
    }
    if (mem.rip) {
      out.push_back(std::uint8_t(((reg & 7) << 3) | 5));
      const auto end = at + out.size() + 4 + imm.size();
      const auto disp = std::uint32_t(mem.rip_target - end);
      for (unsigned i = 0; i < 4; ++i) out.push_back(std::uint8_t(disp >> (8 * i)));
      out.insert(out.end(), imm.begin(), imm.end());
      return out;
    }
    const bool needs_disp = (mem.base & 7) == 5;
    const unsigned mod = mem.disp == 0 && !needs_disp ? 0 : (mem.disp >= -128 && mem.disp <= 127 ? 1 : 2);
    out.push_back(std::uint8_t((mod << 6) | ((reg & 7) << 3) | (sib ? 4 : (mem.base & 7))));
    if (sib) out.push_back(std::uint8_t((mem.scale << 6) | ((mem.index & 7) << 3) | (mem.base & 7)));
    if (mod == 1) out.push_back(std::uint8_t(mem.disp));
    if (mod == 2) for (unsigned i = 0; i < 4; ++i) out.push_back(std::uint8_t(std::uint32_t(mem.disp) >> (8 * i)));
    out.insert(out.end(), imm.begin(), imm.end());
    return out;
  }
};

void push_imm(Insn& in, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) in.imm.push_back(std::uint8_t(value >> (8 * i)));
}

// ---------------------------------------------------------------- programs

struct Node {
  // Frame: PUSH a; PUSH b; body; POP c; POP d. Call: the same frame as a
  // function: CALL f; JMP over it; f: [ENDBR64] frame; RET.
  enum Kind { Plain, Loop, Skip, Projection, Frame, Call } kind = Plain;
  Insn insn;                 // Plain
  unsigned counter = RCX;    // Loop / Projection
  std::uint32_t count = 1;
  unsigned style = 0;        // Loop: 0 DEC+JNZ, 1 SUB 1+JNZ, 2 count-up CMP+JNE, 3 DEC+JNZ rel32
  bool wide = false;
  unsigned cc = 0;           // Skip: condition, 16 = JMP
  std::vector<Node> body;
  unsigned other = RDX;      // Projection: SUB a,b; INC b; CMP a,b; JG
  unsigned pop_a = RAX, pop_b = RCX;  // Frame / Call: where the pushed values land
  bool endbr = false;        // Call: the function starts with ENDBR64
};

struct Program {
  std::vector<Node> nodes;
};

struct Generator {
  Rng& r;
  std::vector<unsigned> locked;      // loop counters of enclosing loops
  std::vector<std::pair<unsigned, std::uint32_t>> indexable;  // countdown counters with bounds

  explicit Generator(Rng& rng) : r(rng) {}

  bool is_locked(unsigned reg) const { return std::find(locked.begin(), locked.end(), reg) != locked.end(); }
  unsigned free_reg() {
    for (;;) {
      const auto reg = kFree[r.below(unsigned(kFree.size()))];
      if (!is_locked(reg)) return reg;
    }
  }
  unsigned any_reg() { return r.chance(85) ? kFree[r.below(unsigned(kFree.size()))] : r.below(16); }

  Mem memory(unsigned span = 8) {
    Mem m;
    if (r.chance(6)) {
      m.rip = true;
      m.rip_target = kBaseA + std::uint64_t(r.below(0x400)) - 0x200;
      return m;
    }
    m.base = kBases[r.below(3)];
    const auto pick = r.below(10);
    if (pick < 2) { m.index = R13; m.scale = r.below(4); }
    else if (pick < 4 && !indexable.empty()) {
      const auto& [counter, bound] = indexable[r.below(unsigned(indexable.size()))];
      m.index = counter;
      m.scale = bound <= 48 ? r.below(4) : 0;
      if (bound > 384) m.index = 4;
    }
    const int limit = 0x2c0 - int(span);
    m.disp = r.chance(40) ? int(r.below(256)) - 128 : int(r.below(unsigned(2 * limit))) - limit;
    if (r.chance(15)) m.disp &= ~15;
    return m;
  }

  void width(Insn& in, unsigned bytes) {
    if (bytes == 2) in.prefixes.push_back(0x66);
    if (bytes == 8) in.w = true;
    if (bytes == 1 && r.chance(30)) in.rex_force = true;
  }
  unsigned pick_width(bool byte_ok) {
    const auto v = r.below(20);
    if (byte_ok && v < 3) return 1;
    if (v < 5) return 2;
    return v < 12 ? 4 : 8;
  }
  // For a byte operand without REX, register numbers 4..7 are AH..BH: they
  // would write RSP/RBP/RSI/RDI's neighbours' high bytes. Force REX then.
  void byte_safe(Insn& in, unsigned bytes) { if (bytes == 1) in.rex_force = true; }

  Insn plain() {
    Insn in;
    const auto pick = r.below(100);
    if (pick < 22) {  // MOV
      const unsigned form = r.below(5);
      const unsigned bytes = pick_width(form < 3);
      width(in, bytes);
      byte_safe(in, bytes);
      in.modrm = true;
      in.reg = form == 1 ? any_reg() : free_reg();
      if (form == 0) { in.opcode = {std::uint8_t(bytes == 1 ? 0x8a : 0x8b)}; in.memory = true; in.mem = memory(bytes); }
      else if (form == 1) { in.opcode = {std::uint8_t(bytes == 1 ? 0x88 : 0x89)}; in.memory = true; in.mem = memory(bytes); }
      else if (form == 2) { in.opcode = {std::uint8_t(bytes == 1 ? 0x8a : 0x8b)}; in.rm = any_reg(); }
      else if (form == 3) {  // B8+r: the assembler adds REX.B/REX.W itself
        in.modrm = false;
        in.rm = free_reg();
        in.reg = 0;
        in.opcode = {std::uint8_t(0xb8 + (in.rm & 7))};
        push_imm(in, interesting(r), bytes == 8 ? 8 : bytes);
      } else {
        in.opcode = {0xc7};
        in.reg = 0;
        if (r.chance(50)) { in.memory = true; in.mem = memory(bytes); }
        else in.rm = free_reg();
        push_imm(in, interesting(r), bytes == 2 ? 2 : 4);
      }
      return in;
    }
    if (pick < 46) {  // ALU
      const unsigned op = r.below(20) < 2 ? 2 + r.below(2) : std::array<unsigned, 6>{0, 1, 4, 5, 6, 7}[r.below(6)];
      const unsigned form = r.below(6);
      const unsigned bytes = pick_width(true);
      width(in, bytes);
      byte_safe(in, bytes);
      in.modrm = true;
      switch (form) {
        case 0: {  // reg, reg in either direction; only the destination is written
          const bool to_reg = r.chance(50);
          in.opcode = {std::uint8_t(op * 8 + (bytes == 1 ? 0 : 1) + (to_reg ? 2 : 0))};
          const auto destination = op == 7 ? any_reg() : free_reg();
          const auto source = any_reg();
          in.reg = to_reg ? destination : source;
          in.rm = to_reg ? source : destination;
          break;
        }
        case 1:  // reg, mem
          in.opcode = {std::uint8_t(op * 8 + (bytes == 1 ? 2 : 3))};
          in.reg = op == 7 ? any_reg() : free_reg();
          in.memory = true;
          in.mem = memory(bytes);
          break;
        case 2:  // mem, reg (read-modify-write, or CMP)
          in.opcode = {std::uint8_t(op * 8 + (bytes == 1 ? 0 : 1))};
          in.reg = any_reg();
          in.memory = true;
          in.mem = memory(bytes);
          break;
        default: {  // immediate group
          const bool small = r.chance(60) && bytes != 1;
          in.opcode = {std::uint8_t(bytes == 1 ? 0x80 : small ? 0x83 : 0x81)};
          in.reg = op;
          if (form == 3 && (op == 7 || r.chance(30))) { in.memory = true; in.mem = memory(bytes); }
          else in.rm = op == 7 ? any_reg() : free_reg();
          push_imm(in, interesting(r), bytes == 1 || small ? 1 : bytes == 2 ? 2 : 4);
        }
      }
      return in;
    }
    if (pick < 52) {  // TEST
      const unsigned bytes = pick_width(true);
      width(in, bytes);
      byte_safe(in, bytes);
      in.modrm = true;
      if (r.chance(60)) {
        in.opcode = {std::uint8_t(bytes == 1 ? 0x84 : 0x85)};
        in.reg = any_reg();
        if (r.chance(30)) { in.memory = true; in.mem = memory(bytes); } else in.rm = any_reg();
      } else {
        in.opcode = {std::uint8_t(bytes == 1 ? 0xf6 : 0xf7)};
        in.reg = 0;
        in.rm = any_reg();
        push_imm(in, interesting(r), bytes == 1 ? 1 : bytes == 2 ? 2 : 4);
      }
      return in;
    }
    if (pick < 57) {  // LEA with arbitrary registers
      const unsigned bytes = r.chance(80) ? (r.chance(50) ? 8 : 4) : 2;
      width(in, bytes);
      in.opcode = {0x8d};
      in.modrm = true;
      in.reg = free_reg();
      in.memory = true;
      in.mem.base = any_reg();
      in.mem.index = r.chance(50) ? any_reg() : 4;
      if (in.mem.index == RSP) in.mem.index = 4;
      in.mem.scale = r.below(4);
      in.mem.disp = r.chance(50) ? int(r.below(256)) - 128 : std::int32_t(r.next());
      return in;
    }
    if (pick < 62) {  // INC/DEC
      const unsigned bytes = pick_width(true);
      width(in, bytes);
      byte_safe(in, bytes);
      in.opcode = {std::uint8_t(bytes == 1 ? 0xfe : 0xff)};
      in.modrm = true;
      in.reg = r.below(2);
      if (r.chance(15)) { in.memory = true; in.mem = memory(bytes); } else in.rm = free_reg();
      return in;
    }
    if (pick < 66) {  // IMUL
      const unsigned bytes = r.chance(50) ? 8 : 4;
      width(in, bytes);
      in.modrm = true;
      in.reg = free_reg();
      if (r.chance(25)) { in.memory = true; in.mem = memory(bytes); } else in.rm = any_reg();
      const auto form = r.below(3);
      if (form == 0) in.opcode = {0x0f, 0xaf};
      else if (form == 1) { in.opcode = {0x6b}; push_imm(in, r.next(), 1); }
      else { in.opcode = {0x69}; push_imm(in, r.next(), 4); }
      return in;
    }
    if (pick < 75) {  // shifts and rotates
      unsigned op;
      do op = r.below(8); while (op == 6);
      const unsigned bytes = r.chance(15) ? 1 : (r.chance(50) ? 8 : 4);
      width(in, bytes);
      byte_safe(in, bytes);
      in.modrm = true;
      in.reg = op;
      in.rm = free_reg();
      const auto form = r.below(3);
      if (form == 0) { in.opcode = {std::uint8_t(bytes == 1 ? 0xc0 : 0xc1)}; push_imm(in, r.chance(80) ? r.below(bytes * 8) : r.below(256), 1); }
      else if (form == 1) in.opcode = {std::uint8_t(bytes == 1 ? 0xd0 : 0xd1)};
      else in.opcode = {std::uint8_t(bytes == 1 ? 0xd2 : 0xd3)};
      return in;
    }
    if (pick < 80) {  // CMOVcc
      const unsigned bytes = r.chance(50) ? 8 : r.chance(80) ? 4 : 2;
      width(in, bytes);
      in.opcode = {0x0f, std::uint8_t(0x40 + r.below(16))};
      in.modrm = true;
      in.reg = free_reg();
      if (r.chance(20)) { in.memory = true; in.mem = memory(bytes); } else in.rm = any_reg();
      return in;
    }
    if (pick < 84) {  // MOVZX/MOVSX/MOVSXD
      const unsigned form = r.below(5);
      const unsigned bytes = r.chance(50) ? 8 : 4;
      width(in, form == 4 ? 8 : bytes);
      in.modrm = true;
      in.reg = free_reg();
      if (form == 4) in.opcode = {0x63};
      else in.opcode = {0x0f, std::uint8_t((form & 2 ? 0xbe : 0xb6) + (form & 1))};
      if (!(form & 1) && form != 4) in.rex_force = true;
      if (r.chance(40)) { in.memory = true; in.mem = memory(4); } else in.rm = any_reg();
      return in;
    }
    if (pick < 92) {  // SSE2 integer, moves and masks (Ether-next and interpreter)
      in.prefixes.push_back(0x66);
      in.modrm = true;
      in.reg = r.below(16);
      const auto form = r.below(6);
      static constexpr std::uint8_t ops[]{0xdb, 0xdf, 0xeb, 0xef, 0xfc, 0xfd, 0xfe, 0xd4, 0xf8, 0xf9, 0xfa, 0xfb,
                                          0x74, 0x75, 0x76, 0x64, 0xda, 0xde};
      if (form <= 2) { in.opcode = {0x0f, ops[r.below(sizeof(ops))]}; in.rm = r.below(16); }
      else if (form == 3) {  // MOVDQU load/store
        in.prefixes.back() = 0xf3;
        in.opcode = {0x0f, std::uint8_t(r.chance(50) ? 0x6f : 0x7f)};
        in.memory = true;
        in.mem = memory(16);
      } else if (form == 4) {  // PMOVMSKB r32, xmm
        in.opcode = {0x0f, 0xd7};
        in.reg = free_reg();
        in.rm = r.below(16);
      } else {  // MOVD/MOVQ xmm <-> GPR
        in.opcode = {0x0f, std::uint8_t(r.chance(50) ? 0x6e : 0x7e)};
        in.w = r.chance(50);
        in.rm = in.opcode[1] == 0x7e ? free_reg() : any_reg();
      }
      return in;
    }
    // Instructions the translator does not take: they end its blocks and
    // must read and write the exact flag image the translated code left.
    const auto form = r.below(14);
    in.modrm = true;
    switch (form) {
      case 0: in.modrm = false; in.opcode = {std::uint8_t(is_locked(RAX) ? 0x90 : 0x9f)}; break;  // LAHF
      case 1: in.modrm = false; in.opcode = {0x9e}; break;  // SAHF
      case 2: in.modrm = false; in.opcode = {std::uint8_t(std::array<std::uint8_t, 3>{0xf5, 0xf8, 0xf9}[r.below(3)])}; break;
      case 3: in.opcode = {0x0f, std::uint8_t(0x90 + r.below(16))}; in.rex_force = true; in.rm = free_reg(); break;
      case 4: in.w = r.chance(50); in.opcode = {std::uint8_t(r.chance(50) ? 0x13 : 0x1b)}; in.reg = free_reg(); in.rm = any_reg(); break;
      case 5: in.w = r.chance(50); in.opcode = {0x0f, 0xa3}; in.reg = any_reg(); in.rm = any_reg(); break;
      case 6: in.w = r.chance(50); in.opcode = {0x0f, std::uint8_t(r.chance(50) ? 0xbc : 0xbd)}; in.reg = free_reg(); in.rm = any_reg(); break;
      case 7: in.w = r.chance(50); in.opcode = {0xf7}; in.reg = 2 + r.below(2); in.rm = free_reg(); break;
      case 8: {  // XCHG between free registers
        in.w = r.chance(50); in.opcode = {0x87}; in.reg = free_reg(); in.rm = free_reg(); break;
      }
      case 9: in.w = true; in.opcode = {0x0f, std::uint8_t(r.chance(50) ? 0xa4 : 0xac)}; in.reg = any_reg(); in.rm = free_reg();
              push_imm(in, r.below(64), 1); break;  // SHLD/SHRD imm
      case 10: in.w = r.chance(50); in.opcode = {0x0f, 0xc1}; in.reg = free_reg(); in.memory = true; in.mem = memory(8); break;  // XADD
      case 11: {  // LOCK ADD/OR/AND/SUB/XOR to memory
        in.prefixes.push_back(0xf0);
        in.w = r.chance(50);
        in.opcode = {std::uint8_t(std::array<std::uint8_t, 5>{0x01, 0x09, 0x21, 0x29, 0x31}[r.below(5)])};
        in.reg = any_reg(); in.memory = true; in.mem = memory(8); break;
      }
      case 12: in.w = r.chance(50); in.opcode = {0xf7}; in.reg = 4 + r.below(2); in.rm = free_reg();
               if (is_locked(RAX) || is_locked(RDX)) { in.opcode = {0x0f, 0xaf}; in.reg = free_reg(); } break;
      default: in.modrm = false; in.opcode = {0x90}; break;
    }
    return in;
  }

  Node leaf() { Node n; n.kind = Node::Plain; n.insn = plain(); return n; }

  std::vector<Node> block(unsigned depth, unsigned length) {
    std::vector<Node> nodes;
    for (unsigned i = 0; i < length; ++i) {
      const auto pick = r.below(100);
      if (depth < 2 && pick < 14) nodes.push_back(loop(depth));
      else if (pick < 22) {
        Node skip;
        skip.kind = Node::Skip;
        skip.cc = r.chance(15) ? 16 : r.below(16);
        skip.body = block(depth + 1, 1 + r.below(3));
        nodes.push_back(std::move(skip));
      } else if (depth < 2 && pick < 24) nodes.push_back(projection());
      else if (depth < 3 && pick < 30) nodes.push_back(stack_frame(depth));
      else nodes.push_back(leaf());
    }
    return nodes;
  }

  Node loop(unsigned depth) {
    Node n;
    n.kind = Node::Loop;
    n.counter = free_reg();
    n.style = r.below(4);
    n.wide = r.chance(40);
    const auto shape = r.below(10);
    n.count = shape < 5 ? 1 + r.below(16) : shape < 8 ? 16 + r.below(80) : 96 + r.below(depth ? 64 : 600);
    locked.push_back(n.counter);
    const bool countdown = n.style != 2;
    if (countdown) indexable.push_back({n.counter, n.count});
    n.body = block(depth + 1, 1 + r.below(depth ? 4 : 9));
    if (countdown) indexable.pop_back();
    locked.pop_back();
    return n;
  }

  // Balanced stack work, as in every compiled function: any register is pushed
  // (RSP too), the values come back into free registers.
  Node stack_frame(unsigned depth) {
    Node n;
    n.kind = r.chance(50) ? Node::Call : Node::Frame;
    n.counter = r.below(16);
    n.other = r.below(16);
    n.endbr = r.chance(50);
    n.body = block(depth + 1, r.below(4));
    n.pop_a = free_reg();
    n.pop_b = free_reg();
    return n;
  }

  // The shape the translator projects in closed form: SUB a,b; INC b; CMP a,b; JG.
  Node projection() {
    Node n;
    n.kind = Node::Projection;
    n.counter = free_reg();
    do n.other = free_reg(); while (n.other == n.counter);
    n.count = 32 + r.below(600);
    return n;
  }
};

struct Assembler {
  std::vector<std::uint8_t> out;
  std::uint64_t here() const { return kCode + out.size(); }
  void bytes(const std::vector<std::uint8_t>& b) { out.insert(out.end(), b.begin(), b.end()); }
  void insn(const Insn& in) {
    if (!in.modrm && in.opcode.size() == 1 && (in.opcode[0] & 0xf8) == 0xb8) {
      // MOV r, imm: REX.B selects r8..r15, REX.W selects imm64.
      std::vector<std::uint8_t> b = in.prefixes;
      const unsigned rex = 0x40 | (in.w ? 8 : 0) | ((in.rm >> 3) & 1);
      if (rex != 0x40) b.push_back(std::uint8_t(rex));
      b.push_back(in.opcode[0]);
      const unsigned size = in.w ? 8 : (std::find(in.prefixes.begin(), in.prefixes.end(), 0x66) != in.prefixes.end() ? 2 : 4);
      for (unsigned i = 0; i < size; ++i) b.push_back(i < in.imm.size() ? in.imm[i] : 0);
      bytes(b);
      return;
    }
    bytes(in.encode(here()));
  }
  void mov_imm(unsigned reg, std::uint64_t value, bool wide) {
    std::vector<std::uint8_t> b;
    const unsigned rex = 0x40 | (wide ? 8 : 0) | ((reg >> 3) & 1);
    if (rex != 0x40) b.push_back(std::uint8_t(rex));
    b.push_back(std::uint8_t(0xb8 + (reg & 7)));
    for (unsigned i = 0; i < (wide ? 8U : 4U); ++i) b.push_back(std::uint8_t(value >> (8 * i)));
    bytes(b);
  }
  void reg_op(std::uint8_t opcode, unsigned reg_field, unsigned rm, bool wide, std::vector<std::uint8_t> imm = {}) {
    std::vector<std::uint8_t> b;
    const unsigned rex = 0x40 | (wide ? 8 : 0) | ((reg_field >> 3) & 1) << 2 | ((rm >> 3) & 1);
    if (rex != 0x40) b.push_back(std::uint8_t(rex));
    b.push_back(opcode);
    b.push_back(std::uint8_t(0xc0 | ((reg_field & 7) << 3) | (rm & 7)));
    b.insert(b.end(), imm.begin(), imm.end());
    bytes(b);
  }
  // Jcc/JMP to `target` (backward) or a placeholder to patch (forward).
  void jump_back(unsigned cc, std::uint64_t target, bool force_near) {
    const auto short_disp = std::int64_t(target) - std::int64_t(here() + 2);
    if (!force_near && short_disp >= -128) {
      out.push_back(std::uint8_t(cc == 16 ? 0xeb : 0x70 + cc));
      out.push_back(std::uint8_t(short_disp));
      return;
    }
    const auto near_disp = std::int64_t(target) - std::int64_t(here() + (cc == 16 ? 5 : 6));
    if (cc == 16) out.push_back(0xe9); else { out.push_back(0x0f); out.push_back(std::uint8_t(0x80 + cc)); }
    for (unsigned i = 0; i < 4; ++i) out.push_back(std::uint8_t(std::uint32_t(near_disp) >> (8 * i)));
  }

  void nodes(const std::vector<Node>& list) {
    for (const auto& node : list) {
      switch (node.kind) {
        case Node::Plain: insn(node.insn); break;
        case Node::Loop: {
          const bool up = node.style == 2;
          mov_imm(node.counter, up ? 0 : node.count, node.wide && node.count > 0);
          const auto head = here();
          nodes(node.body);
          if (node.style == 0 || node.style == 3) reg_op(0xff, 1, node.counter, node.wide);               // DEC
          else if (node.style == 1) reg_op(0x83, 5, node.counter, node.wide, {1});                        // SUB 1
          else {
            reg_op(0xff, 0, node.counter, node.wide);                                                    // INC
            reg_op(0x81, 7, node.counter, node.wide, {std::uint8_t(node.count), std::uint8_t(node.count >> 8),
                                                      std::uint8_t(node.count >> 16), std::uint8_t(node.count >> 24)});  // CMP
          }
          jump_back(5, head, node.style == 3);  // JNZ/JNE
          break;
        }
        case Node::Skip: {
          const auto at = out.size();
          if (node.cc == 16) { out.push_back(0xe9); } else { out.push_back(0x0f); out.push_back(std::uint8_t(0x80 + node.cc)); }
          const auto patch = out.size();
          out.insert(out.end(), 4, 0);
          nodes(node.body);
          const auto disp = std::uint32_t(out.size() - (patch + 4));
          for (unsigned i = 0; i < 4; ++i) out[patch + i] = std::uint8_t(disp >> (8 * i));
          // Prefer the short form when it fits, as compilers do.
          if (disp < 128) {
            std::vector<std::uint8_t> body(out.begin() + std::ptrdiff_t(patch + 4), out.end());
            out.resize(at);
            out.push_back(std::uint8_t(node.cc == 16 ? 0xeb : 0x70 + node.cc));
            out.push_back(std::uint8_t(disp));
            // RIP-relative operands inside the body move by the shrink; re-emit.
            nodes(node.body);
            (void)body;
          }
          break;
        }
        case Node::Frame: case Node::Call: {
          const auto stack_op = [&](unsigned opcode, unsigned reg) {
            if (reg >= 8) out.push_back(0x41);
            out.push_back(std::uint8_t(opcode + (reg & 7)));
          };
          std::size_t over = 0;
          if (node.kind == Node::Call) {
            out.insert(out.end(), {0xe8, 5, 0, 0, 0});  // CALL f, right after the JMP
            out.push_back(0xe9);                        // JMP over f
            over = out.size();
            out.insert(out.end(), 4, 0);
            if (node.endbr) out.insert(out.end(), {0xf3, 0x0f, 0x1e, 0xfa});
          }
          stack_op(0x50, node.counter);
          stack_op(0x50, node.other);
          nodes(node.body);
          stack_op(0x58, node.pop_b);
          stack_op(0x58, node.pop_a);
          if (node.kind == Node::Call) {
            out.push_back(0xc3);
            const auto disp = std::uint32_t(out.size() - (over + 4));
            for (unsigned i = 0; i < 4; ++i) out[over + i] = std::uint8_t(disp >> (8 * i));
          }
          break;
        }
        case Node::Projection: {
          mov_imm(node.counter, node.count * 3ULL, true);
          mov_imm(node.other, 1, true);
          const auto head = here();
          reg_op(0x29, node.other, node.counter, true);  // SUB a,b
          reg_op(0xff, 0, node.other, true);             // INC b
          reg_op(0x39, node.other, node.counter, true);  // CMP a,b
          jump_back(15, head, false);                    // JG
          break;
        }
      }
    }
  }
};

std::vector<std::uint8_t> assemble(const Program& program) {
  Assembler a;
  a.nodes(program.nodes);
  a.out.push_back(0xf4);  // HLT
  return a.out;
}

// ---------------------------------------------------------------- machines

struct Initial {
  std::array<std::uint64_t, 16> regs{};
  std::uint32_t eflags = 2;
  std::uint32_t mxcsr = 0x1f80;
  std::array<std::array<std::uint8_t, 16>, 16> xmm{};
  std::vector<std::uint8_t> data;
};

Initial random_initial(Rng& r) {
  Initial s;
  for (auto& v : s.regs) v = interesting(r);
  s.regs[RBX] = kBaseA;
  s.regs[RBP] = kBaseB;
  s.regs[R12] = kBaseC;
  s.regs[R13] = r.below(32);
  s.regs[RSP] = kStack;
  s.eflags = 2 | std::uint32_t(r.next() & kArith);
  for (auto& x : s.xmm) for (auto& b : x) b = std::uint8_t(r.chance(20) ? 0 : r.next());
  s.data.resize(kDataBytes);
  for (std::size_t i = 0; i < kDataBytes; i += 8) {
    const auto v = r.chance(25) ? interesting(r) : r.next();
    std::memcpy(s.data.data() + i, &v, 8);
  }
  return s;
}

enum class Mode { Reference, Serial, Bus, Live };
constexpr const char* kModeNames[]{"reference", "serial", "bus", "live"};

struct Result {
  bool faulted = false, halted = false;
  std::string fault;
  std::uint64_t rip = 0, retired = 0;
  std::array<std::uint64_t, 16> regs{};
  std::uint32_t eflags = 0, mxcsr = 0;
  std::array<std::array<std::uint8_t, 16>, 16> xmm{};
  std::vector<std::uint8_t> data;
  std::uint64_t translated_steps = 0, prefix_steps = 0, chain_links = 0, elapsed_ns = 0;
};

struct Fixture {
  PcMachine machine;
  Mode mode;
  cosmic_pc::BusMutex bus_mutex;
  explicit Fixture(Mode m) : mode(m) {
    machine.boot_long_mode_demo();
    machine.run(4000);
    auto& cpu = machine.cpu;
    if (!cpu.is_long_mode() || !cpu.halted || cpu.fault) throw std::runtime_error("fixture did not reach long mode");
    cpu.use_windows_x64_profile();
    cpu.cr0 = (cpu.cr0 & ~0xcU) | 0x2U;
    cpu.cr4 |= 0x600U;
    cpu.idtr = {0, 0};
    if (mode == Mode::Reference) return;
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
#if defined(MUNDO_X_PC_ETHER_NEXT)
    cpu.enable_ether_next();
#endif
    machine.enable_boot_acceleration();
    cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    cpu.set_law_composer(true);
    cpu.enable_laplace_circuit(true);
    const auto dispatch = [](const Cpu::EtherBranchTask& task) { task(0); task(1); return 2U; };
    cpu.configure_ether_branches(mode == Mode::Live ? Cpu::EtherBranchMode::Live : Cpu::EtherBranchMode::Prepare,
                                 dispatch);
  }

  Result run(const std::vector<std::uint8_t>& code, const Initial& s, std::uint64_t cap) {
    auto& cpu = machine.cpu;
    cpu.fault.reset();
    cpu.halted = false;
    for (unsigned i = 0; i < 16; ++i) cpu.regs[i] = s.regs[i];
    cpu.eflags = s.eflags;
    cpu.mxcsr = s.mxcsr;
    cpu.xmm = s.xmm;
    cpu.memory.write_block(kData, s.data.data(), s.data.size());
    auto padded = code;
    padded.resize(code.size() + 32, 0xf4);
    cpu.memory.write_block(kCode, padded.data(), padded.size());
    cpu.eip = kCode;
    const auto before = cpu.instructions;
    const auto native_before = cpu.ether_arm64_stats().steps;
    const auto prefix_before = cpu.ether_arm64_stats().prefix_steps;
    const auto chain_before = cpu.ether_arm64_stats().chain_links;
    Result out;
    const auto started = std::chrono::steady_clock::now();
    if (mode == Mode::Reference) {
      while (!cpu.halted && cpu.instructions - before < cap) {
        if (cpu.step() == StepResult::Faulted || cpu.fault) break;
      }
    } else {
      std::unique_lock<cosmic_pc::BusMutex> lock(bus_mutex, std::defer_lock);
      if (mode == Mode::Bus) lock.lock();
      bool paused = false;
      unsigned stalls = 0;
      while (!cpu.halted && !cpu.fault && cpu.instructions - before < cap && stalls < 8) {
        const auto start = cpu.instructions;
        paused = false;
        machine.run(65536, PcMachine::RunClock::time_point::max(), false,
                    mode == Mode::Bus ? &lock : nullptr, mode == Mode::Bus ? &paused : nullptr);
        stalls = cpu.instructions == start ? stalls + 1 : 0;
      }
    }
    out.elapsed_ns = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count());
    cpu.materialize_ether_flags();
    out.faulted = cpu.fault.has_value();
    if (cpu.fault) out.fault = cpu.fault->describe();
    out.halted = cpu.halted;
    out.rip = cpu.eip;
    out.retired = cpu.instructions - before;
    for (unsigned i = 0; i < 16; ++i) out.regs[i] = cpu.regs[i];
    out.eflags = cpu.eflags;
    out.mxcsr = cpu.mxcsr;
    out.xmm = cpu.xmm;
    out.data.resize(kDataBytes);
    cpu.memory.read_block(kData, out.data.data(), kDataBytes);
    out.translated_steps = cpu.ether_arm64_stats().steps - native_before;
    out.prefix_steps = cpu.ether_arm64_stats().prefix_steps - prefix_before;
    out.chain_links = cpu.ether_arm64_stats().chain_links - chain_before;
    return out;
  }
};

std::string difference(const Result& a, const Result& b) {
  std::ostringstream out;
  out << std::hex;
  if (a.faulted != b.faulted || a.halted != b.halted)
    out << " faulted/halted ref=" << a.faulted << '/' << a.halted << " got=" << b.faulted << '/' << b.halted
        << " [" << a.fault << "] [" << b.fault << ']';
  if (a.rip != b.rip) out << " rip ref=" << a.rip << " got=" << b.rip;
  if (a.retired != b.retired) out << " retired ref=" << std::dec << a.retired << " got=" << b.retired << std::hex;
  for (unsigned i = 0; i < 16; ++i)
    if (a.regs[i] != b.regs[i]) out << ' ' << kRegNames[i] << " ref=" << a.regs[i] << " got=" << b.regs[i];
  const std::uint32_t mask = kArith | Cpu::DF;
  if ((a.eflags & mask) != (b.eflags & mask)) out << " eflags ref=" << (a.eflags & mask) << " got=" << (b.eflags & mask);
  if (a.mxcsr != b.mxcsr) out << " mxcsr ref=" << a.mxcsr << " got=" << b.mxcsr;
  for (unsigned i = 0; i < 16; ++i) if (a.xmm[i] != b.xmm[i]) out << " xmm" << std::dec << i << std::hex;
  for (std::size_t i = 0; i < a.data.size(); ++i) {
    if (a.data[i] == b.data[i]) continue;
    out << " memory@" << (kData + i) << " ref=" << unsigned(a.data[i]) << " got=" << unsigned(b.data[i]);
    break;
  }
  return out.str();
}

std::string hex(const std::vector<std::uint8_t>& bytes) {
  std::ostringstream out;
  out << std::hex << std::setfill('0');
  for (std::size_t i = 0; i < bytes.size(); ++i) out << (i ? " " : "") << std::setw(2) << unsigned(bytes[i]);
  return out.str();
}

// Remove plain instructions while the mismatch persists.
void reduce(std::vector<Node>& nodes, const std::function<bool()>& still_fails) {
  for (std::size_t i = 0; i < nodes.size();) {
    auto saved = nodes[i];
    if (saved.kind == Node::Plain) {
      nodes.erase(nodes.begin() + std::ptrdiff_t(i));
      if (still_fails()) continue;
      nodes.insert(nodes.begin() + std::ptrdiff_t(i), saved);
    } else if (!saved.body.empty()) {
      reduce(nodes[i].body, still_fails);
    }
    ++i;
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t seed = 0x45746865724655ULL, programs = 400;
  unsigned show = 4;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string flag = argv[i];
    if (flag == "--seed") seed = std::strtoull(argv[i + 1], nullptr, 0);
    else if (flag == "--programs") programs = std::strtoull(argv[i + 1], nullptr, 0);
    else if (flag == "--show") show = unsigned(std::strtoul(argv[i + 1], nullptr, 0));
    // --memory-chains on: memory blocks also link into native chains (serial mode).
    else if (flag == "--memory-chains") Cpu::set_ether_memory_chains(std::string(argv[i + 1]) == "on");
  }
  try {
    Fixture reference(Mode::Reference), serial(Mode::Serial), bus(Mode::Bus), live(Mode::Live);
    std::array<Fixture*, 3> candidates{&serial, &bus, &live};
    Rng rng{seed};
    std::uint64_t compared = 0, mismatches = 0, steps = 0, translated = 0, prefix = 0, chain_links = 0;
    std::uint64_t reference_ns = 0, candidate_ns = 0;
    constexpr std::uint64_t cap = 3'000'000;
    for (std::uint64_t n = 0; n < programs; ++n) {
      Rng program_rng{rng.next()};
      Generator generator(program_rng);
      Program program;
      program.nodes = generator.block(0, 4 + program_rng.below(28));
      const auto initial = random_initial(program_rng);
      const auto code = assemble(program);
      const auto expected = reference.run(code, initial, cap);
      if (!expected.halted || expected.faulted) {
        std::cerr << "program " << n << " did not finish in the reference: " << expected.fault << '\n';
        return 1;
      }
      steps += expected.retired;
      reference_ns += expected.elapsed_ns;
      for (auto* candidate : candidates) {
        const auto got = candidate->run(code, initial, cap);
        translated += got.translated_steps;
        prefix += got.prefix_steps;
        chain_links += got.chain_links;
        candidate_ns += got.elapsed_ns;
        ++compared;
        const auto diff = difference(expected, got);
        if (diff.empty()) continue;
        ++mismatches;
        if (mismatches > show) continue;
        // Reduce the program while the same mode keeps disagreeing.
        auto reduced = program;
        reduce(reduced.nodes, [&] {
          const auto c = assemble(reduced);
          const auto e = reference.run(c, initial, cap);
          return e.halted && !difference(e, candidate->run(c, initial, cap)).empty();
        });
        const auto small = assemble(reduced);
        const auto e = reference.run(small, initial, cap);
        const auto g = candidate->run(small, initial, cap);
        std::cout << "MISMATCH program=" << n << " mode=" << kModeNames[int(candidate->mode)] << diff << '\n'
                  << "  reduced:" << difference(e, g) << "\n  code: " << hex(small) << "\n  initial:";
        for (unsigned i = 0; i < 16; ++i) std::cout << ' ' << kRegNames[i] << '=' << std::hex << initial.regs[i];
        std::cout << " eflags=" << initial.eflags << std::dec << '\n';
      }
    }
    std::cout << "ether differential fuzz: seed=0x" << std::hex << seed << std::dec << " programs=" << programs
              << " comparisons=" << compared << " mismatches=" << mismatches
              << " reference_steps=" << steps << " translated_steps=" << translated
              << " arm64_blocks=" << (Cpu::ether_arm64_host() ? "yes" : "no")
              << " prefix_steps=" << prefix << " chain_links=" << chain_links << " reference_ns=" << reference_ns
              << " candidates_ns=" << candidate_ns << '\n';
    return mismatches ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
