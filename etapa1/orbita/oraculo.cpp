// Oráculo de Órbita: programas al azar desde una representación propia, que se
// codifica a bytes x86 aquí mismo y se interpreta aquí mismo, sin usar el
// decodificador de Órbita. Órbita recibe solo los bytes. Se compara todo:
// registros, RIP, pasos, memoria, motivo de salida y banderas.
#include "x86_orbita.hpp"
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace o = cosmic_pc::orbita;
using U = std::uint64_t;

constexpr U kBase = 0x00600000ULL, kSize = 1u << 16, kReadOnly = kSize - 4096;
constexpr U kHead = 0x401000ULL;

struct Memory {
  std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kSize);
  bool in(U linear, U n) const { return linear >= kBase && linear + n <= kBase + kSize && linear + n >= linear; }
  static int read(void* self, U linear, U n, U* value) {
    auto& m = *static_cast<Memory*>(self);
    if (!m.in(linear, n)) return 1;
    U v = 0;
    std::memcpy(&v, m.bytes.data() + (linear - kBase), n);
    *value = v;
    return 0;
  }
  static int write(void* self, U linear, U n, U value) {
    auto& m = *static_cast<Memory*>(self);
    if (!m.in(linear, n) || linear + n > kBase + kReadOnly) return 1;
    std::memcpy(m.bytes.data() + (linear - kBase), &value, n);
    return 0;
  }
};

struct Arg {
  enum Type { None, Reg, Mem, Imm } type = None;
  unsigned reg = 0, base = 16, index = 16, scale = 0;
  bool rip = false;      // [rip + disp] hacia una dirección absoluta en disp
  bool high = false;     // AH, CH, DH, BH
  std::int64_t disp = 0;
  U imm = 0;
};
struct T {
  enum Kind { Mov, Movzx, Movsx, Lea, Alu, Inc, Dec, Not, Neg, Shift, Mul, Jcc, Jmp, Nop } kind = Nop;
  enum Op { Add, Or, And, Sub, Xor, Cmp, Test, Shl, Shr, Sar } op = Add;
  unsigned width = 8, source_width = 1, cond = 0;
  Arg dst, src;
  int target = 0;        // índice de instrucción; -1 = fuera, antes; 1000 = fuera, después
  bool rel32 = false, imm32 = false, acc = false, three = false;
  U imm3 = 0;
  unsigned offset = 0, end = 0;
};

// ---- codificador x86 propio del oráculo ----
struct Encoder {
  std::vector<std::uint8_t> out;
  struct Fix { unsigned at, size, ins; int target; };
  struct RipFix { unsigned at; U absolute; unsigned ins; };
  std::vector<Fix> fixes;
  std::vector<RipFix> rips;

  void b(unsigned v) { out.push_back(std::uint8_t(v)); }
  void imm(U v, unsigned n) { for (unsigned k = 0; k < n; ++k) b(unsigned(v >> (8 * k)) & 255); }

  // Emite REX, opcode(s), ModRM/SIB/desplazamiento para (reg, rm).
  bool word = false, reg_high = false;
  void modrm(std::initializer_list<unsigned> opcode, unsigned reg, const Arg& rm, bool w, bool byte_op, unsigned ins) {
    const bool high = reg_high || (rm.type == Arg::Reg && rm.high);
    if (reg_high) reg += 4;
    Arg low = rm;
    if (rm.type == Arg::Reg && rm.high) low.reg += 4;
    modrm_raw(opcode, reg, low, w, byte_op && !high, ins);
  }
  void modrm_raw(std::initializer_list<unsigned> opcode, unsigned reg, const Arg& rm, bool w, bool byte_op, unsigned ins) {
    if (word) b(0x66);
    unsigned rex = (w ? 8 : 0) | ((reg & 8) ? 4 : 0);
    if (rm.type == Arg::Reg) rex |= (rm.reg & 8) ? 1 : 0;
    else { if (rm.index < 16 && (rm.index & 8)) rex |= 2; if (rm.base < 16 && (rm.base & 8)) rex |= 1; }
    const bool need = rex || (byte_op && ((reg >= 4 && reg < 8) || (rm.type == Arg::Reg && rm.reg >= 4 && rm.reg < 8)));
    if (need) b(0x40 | rex);
    for (unsigned v : opcode) b(v);
    const unsigned r = (reg & 7) << 3;
    if (rm.type == Arg::Reg) { b(0xc0 | r | (rm.reg & 7)); return; }
    if (rm.rip) { b(r | 5); rips.push_back({unsigned(out.size()), U(rm.disp), ins}); imm(0, 4); return; }
    const bool sib = rm.index < 16 || rm.base == 16 || (rm.base & 7) == 4;
    unsigned mod = 0, disp_bytes = 0;
    if (rm.base == 16) { mod = 0; disp_bytes = 4; }
    else if (rm.disp == 0 && (rm.base & 7) != 5) { mod = 0; }
    else if (rm.disp >= -128 && rm.disp <= 127) { mod = 1; disp_bytes = 1; }
    else { mod = 2; disp_bytes = 4; }
    if (sib) {
      b(mod << 6 | r | 4);
      b(rm.scale << 6 | ((rm.index < 16 ? rm.index : 4) & 7) << 3 | ((rm.base < 16 ? rm.base : 5) & 7));
    } else b(mod << 6 | r | (rm.base & 7));
    imm(U(rm.disp), disp_bytes);
  }

  void one(T& t, unsigned ins) {
    t.offset = unsigned(out.size());
    const bool w = t.width == 8, byte = t.width == 1;
    word = t.width == 2 && t.kind != T::Movzx && t.kind != T::Movsx;
    reg_high = false;
    const unsigned wide_imm = t.width == 2 ? 2 : 4;
    auto with_reg = [&](const Arg& r) { reg_high = r.high; return r.reg; };
    static const unsigned family[] = {0, 1, 4, 5, 6, 7};
    switch (t.kind) {
      case T::Nop: b(0x90); break;
      case T::Alu:
        if (t.op == T::Test) {
          if (t.src.type == Arg::Imm && t.acc) { if (word) b(0x66); if (w) b(0x48); b(byte ? 0xa8 : 0xa9); imm(t.src.imm, byte ? 1 : wide_imm); }
          else if (t.src.type == Arg::Imm) { modrm({byte ? 0xf6u : 0xf7u}, 0, t.dst, w, byte, ins); imm(t.src.imm, byte ? 1 : wide_imm); }
          else modrm({byte ? 0x84u : 0x85u}, with_reg(t.src), t.dst, w, byte, ins);
        } else if (t.src.type == Arg::Imm && t.acc) {
          if (word) b(0x66);
          if (w) b(0x48);
          b(family[t.op] << 3 | 4 | (byte ? 0u : 1u));
          imm(t.src.imm, byte ? 1 : wide_imm);
        } else if (t.src.type == Arg::Imm) {
          const bool small = !byte && !t.imm32;
          modrm({byte ? 0x80u : small ? 0x83u : 0x81u}, family[t.op], t.dst, w, byte, ins);
          imm(t.src.imm, (byte || small) ? 1 : wide_imm);
        } else if (t.dst.type == Arg::Reg && (t.src.type == Arg::Mem || t.rel32)) {
          modrm({family[t.op] << 3 | 2 | (byte ? 0u : 1u)}, with_reg(t.dst), t.src, w, byte, ins);
        } else {
          modrm({family[t.op] << 3 | (byte ? 0u : 1u)}, with_reg(t.src), t.dst, w, byte, ins);
        }
        break;
      case T::Mov:
        if (t.src.type == Arg::Imm) {
          if (t.dst.type == Arg::Reg && !byte && t.imm32) {
            if (word) b(0x66);
            const unsigned rex = (w ? 8 : 0) | ((t.dst.reg & 8) ? 1 : 0);
            if (rex) b(0x40 | rex);
            b(0xb8 | (t.dst.reg & 7));
            imm(t.src.imm, t.width);
          } else { modrm({byte ? 0xc6u : 0xc7u}, 0, t.dst, w, byte, ins); imm(t.src.imm, byte ? 1 : wide_imm); }
        } else if (t.dst.type == Arg::Reg && (t.src.type == Arg::Mem || t.rel32)) {
          modrm({byte ? 0x8au : 0x8bu}, with_reg(t.dst), t.src, w, byte, ins);
        } else modrm({byte ? 0x88u : 0x89u}, with_reg(t.src), t.dst, w, byte, ins);
        break;
      case T::Movzx: modrm({0x0fu, t.source_width == 1 ? 0xb6u : 0xb7u}, t.dst.reg, t.src, w, t.source_width == 1 && t.src.type == Arg::Reg, ins); break;
      case T::Mul:
        if (t.three) {
          const bool small = std::int64_t(t.imm3) >= -128 && std::int64_t(t.imm3) <= 127 && !t.imm32;
          modrm({small ? 0x6bu : 0x69u}, t.dst.reg, t.src, w, false, ins);
          imm(t.imm3, small ? 1 : 4);
        } else modrm({0x0fu, 0xafu}, t.dst.reg, t.src, w, false, ins);
        break;
      case T::Movsx:
        if (t.acc) { if (t.width == 8) b(0x48); b(0x98); }
        else if (t.source_width == 4) modrm({0x63u}, t.dst.reg, t.src, true, false, ins);
        else modrm({0x0fu, t.source_width == 1 ? 0xbeu : 0xbfu}, t.dst.reg, t.src, w, t.source_width == 1 && t.src.type == Arg::Reg, ins);
        break;
      case T::Lea: modrm({0x8du}, t.dst.reg, t.src, w, false, ins); break;
      case T::Inc: modrm({byte ? 0xfeu : 0xffu}, 0, t.dst, w, byte, ins); break;
      case T::Dec: modrm({byte ? 0xfeu : 0xffu}, 1, t.dst, w, byte, ins); break;
      case T::Not: modrm({byte ? 0xf6u : 0xf7u}, 2, t.dst, w, byte, ins); break;
      case T::Neg: modrm({byte ? 0xf6u : 0xf7u}, 3, t.dst, w, byte, ins); break;
      case T::Shift: {
        const unsigned digit = t.op == T::Shl ? 4 : t.op == T::Shr ? 5 : 7;
        if (t.src.imm == 1 && t.imm32) modrm({byte ? 0xd0u : 0xd1u}, digit, t.dst, w, byte, ins);
        else { modrm({byte ? 0xc0u : 0xc1u}, digit, t.dst, w, byte, ins); b(unsigned(t.src.imm)); }
        break;
      }
      case T::Jcc:
        if (t.rel32) { b(0x0f); b(0x80 | t.cond); fixes.push_back({unsigned(out.size()), 4, ins, t.target}); imm(0, 4); }
        else { b(0x70 | t.cond); fixes.push_back({unsigned(out.size()), 1, ins, t.target}); b(0); }
        break;
      case T::Jmp:
        if (t.rel32) { b(0xe9); fixes.push_back({unsigned(out.size()), 4, ins, t.target}); imm(0, 4); }
        else { b(0xeb); fixes.push_back({unsigned(out.size()), 1, ins, t.target}); b(0); }
        break;
    }
    t.end = unsigned(out.size());
  }
};

constexpr int kOutBefore = -1, kOutAfter = 1000;

struct Program {
  std::vector<T> ins;
  std::vector<std::uint8_t> bytes;
  U address(int target) const {
    if (target == kOutBefore) return kHead - 64;
    if (target == kOutAfter) return kHead + bytes.size() + 40;
    return kHead + ins[std::size_t(target)].offset;
  }
  bool encode() {
    Encoder e;
    for (unsigned k = 0; k < ins.size(); ++k) e.one(ins[k], k);
    bytes = e.out;
    for (const auto& f : e.fixes) {
      const std::int64_t delta = std::int64_t(address(f.target)) - std::int64_t(kHead + f.at + f.size);
      if (f.size == 1 && (delta < -128 || delta > 127)) return false;
      for (unsigned k = 0; k < f.size; ++k) bytes[f.at + k] = std::uint8_t(U(delta) >> (8 * k));
    }
    for (const auto& r : e.rips) {
      const std::int64_t delta = std::int64_t(r.absolute) - std::int64_t(kHead + ins[r.ins].end);
      for (unsigned k = 0; k < 4; ++k) bytes[r.at + k] = std::uint8_t(U(delta) >> (8 * k));
    }
    return true;
  }
};

// ---- referencia ----
enum : U { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, OF = 2048 };
struct Machine {
  U regs[16]{}, rip = 0, steps = 0, flags = 2, exit = 0;
};

static U mask_of(unsigned width) { return width == 8 ? ~0ULL : (1ULL << (8 * width)) - 1; }
static U get(const Machine& m, unsigned reg, unsigned width, bool high = false) {
  return high ? (m.regs[reg] >> 8) & 255 : m.regs[reg] & mask_of(width);
}
static void put(Machine& m, unsigned reg, unsigned width, U v, bool high = false) {
  if (high) m.regs[reg] = (m.regs[reg] & ~0xff00ULL) | (v & 255) << 8;
  else if (width == 8) m.regs[reg] = v;
  else if (width == 4) m.regs[reg] = v & 0xffffffffULL;
  else m.regs[reg] = (m.regs[reg] & ~mask_of(width)) | (v & mask_of(width));
}
static U linear(const Machine& m, const Arg& a) {
  if (a.rip) return U(a.disp);
  U v = U(a.disp);
  if (a.base < 16) v += m.regs[a.base];
  if (a.index < 16) v += m.regs[a.index] << a.scale;
  return v;
}
static bool condition(unsigned cc, U f) {
  const bool cf = f & CF, zf = f & ZF, sf = f & SF, of = f & OF, pf = f & PF;
  bool r = false;
  switch (cc >> 1) {
    case 0: r = of; break; case 1: r = cf; break; case 2: r = zf; break; case 3: r = cf || zf; break;
    case 4: r = sf; break; case 5: r = pf; break; case 6: r = sf != of; break; default: r = zf || sf != of;
  }
  return (cc & 1) ? !r : r;
}
static void result_flags(Machine& m, U r, unsigned width) {
  const U mask = mask_of(width), sign = 1ULL << (8 * width - 1);
  r &= mask;
  m.flags &= ~(PF | ZF | SF);
  if (!r) m.flags |= ZF;
  if (r & sign) m.flags |= SF;
  if (!(__builtin_popcountll(r & 255) & 1)) m.flags |= PF;
}
static U arithmetic(Machine& m, T::Op op, T::Kind kind, U a, U b, unsigned width) {
  const U mask = mask_of(width), sign = 1ULL << (8 * width - 1);
  a &= mask; b &= mask;
  U r = 0;
  const bool keep_carry = kind == T::Inc || kind == T::Dec;
  const U carry = m.flags & CF;
  const bool logical = op == T::And || op == T::Test || op == T::Or || op == T::Xor;
  m.flags &= ~(CF | OF | (logical ? U(0) : U(AF)));     // las lógicas conservan AF
  switch (op) {
    case T::Add:
      r = (a + b) & mask;
      if (r < a) m.flags |= CF;
      if ((a ^ b ^ r) & 16) m.flags |= AF;
      if ((~(a ^ b) & (a ^ r)) & sign) m.flags |= OF;
      break;
    case T::Sub: case T::Cmp:
      r = (a - b) & mask;
      if (a < b) m.flags |= CF;
      if ((a ^ b ^ r) & 16) m.flags |= AF;
      if (((a ^ b) & (a ^ r)) & sign) m.flags |= OF;
      break;
    case T::And: case T::Test: r = a & b; break;
    case T::Or: r = a | b; break;
    case T::Xor: r = a ^ b; break;
    default: break;
  }
  if (keep_carry) m.flags = (m.flags & ~CF) | carry;
  result_flags(m, r, width);
  return r;
}

struct Run { Machine machine; Memory memory; };

static void reference(const Program& p, Run& run, U limit) {
  Machine& m = run.machine;
  Memory& mem = run.memory;
  unsigned pc = 0;
  m.steps = 0;
  auto leave = [&](U rip, U why) { m.rip = rip; m.exit = why; };
  for (;;) {
    if (pc >= p.ins.size()) return leave(kHead + p.bytes.size(), o::Left);
    const T& t = p.ins[pc];
    const U here = kHead + t.offset;
    auto load = [&](const Arg& a, unsigned width, U& v) {
      if (a.type == Arg::Reg) { v = get(m, a.reg, width, a.high); return true; }
      if (a.type == Arg::Imm) { v = a.imm & mask_of(width); return true; }
      return Memory::read(&mem, linear(m, a), width, &v) == 0;
    };
    auto save = [&](const Arg& a, unsigned width, U v) {
      if (a.type == Arg::Reg) { put(m, a.reg, width, v, a.high); return true; }
      return Memory::write(&mem, linear(m, a), width, v & mask_of(width)) == 0;
    };
    // Una escritura rechazada no debe dejar rastro: se prueba antes de tocar nada.
    auto can_write = [&](const Arg& a, unsigned width) {
      if (a.type != Arg::Mem) return true;
      const U at = linear(m, a);
      return mem.in(at, width) && at + width <= kBase + kReadOnly;
    };
    U a = 0, b = 0;
    switch (t.kind) {
      case T::Nop: break;
      case T::Mov:
        if (!load(t.src, t.width, b) || !can_write(t.dst, t.width)) return leave(here, o::Memory);
        save(t.dst, t.width, b);
        break;
      case T::Movzx:
        if (!load(t.src, t.source_width, b)) return leave(here, o::Memory);
        put(m, t.dst.reg, t.width == 8 ? 8 : 4, b);
        break;
      case T::Movsx: {
        if (!load(t.src, t.source_width, b)) return leave(here, o::Memory);
        const unsigned shift = 64 - 8 * t.source_width;
        put(m, t.dst.reg, t.width, U(std::int64_t(b << shift) >> shift));
        break;
      }
      case T::Lea: put(m, t.dst.reg, t.width, linear(m, t.src)); break;
      case T::Not: put(m, t.dst.reg, t.width, ~get(m, t.dst.reg, t.width, t.dst.high), t.dst.high); break;
      case T::Neg: put(m, t.dst.reg, t.width, arithmetic(m, T::Sub, T::Alu, 0, get(m, t.dst.reg, t.width, t.dst.high), t.width), t.dst.high); break;
      case T::Shift: {
        const unsigned bits = 8 * t.width, count = unsigned(t.src.imm);
        const U mask = mask_of(t.width), sign = 1ULL << (bits - 1);
        a = get(m, t.dst.reg, t.width, t.dst.high);
        U r = 0;
        m.flags &= ~(CF | (count == 1 ? U(OF) : U(0)));   // AF se conserva; OF también si la cuenta pasa de 1
        if (t.op == T::Shl) {
          r = (a << count) & mask;
          if ((a >> (bits - count)) & 1) m.flags |= CF;
          if (count == 1 && (((r & sign) != 0) != ((m.flags & CF) != 0))) m.flags |= OF;
        } else if (t.op == T::Shr) {
          r = a >> count;
          if ((a >> (count - 1)) & 1) m.flags |= CF;
          if (count == 1 && (a & sign)) m.flags |= OF;
        } else {
          const unsigned shift = 64 - bits;
          r = U(std::int64_t(a << shift) >> shift >> count) & mask;
          if ((a >> (count - 1)) & 1) m.flags |= CF;
        }
        result_flags(m, r, t.width);
        put(m, t.dst.reg, t.width, r, t.dst.high);
        break;
      }
      case T::Mul: {
        if (!load(t.src, t.width, b)) return leave(here, o::Memory);
        a = t.three ? b : get(m, t.dst.reg, t.width);
        if (t.three) b = t.imm3 & mask_of(t.width);
        const unsigned lift = 64 - 8 * t.width;
        const auto full = __int128(std::int64_t(a << lift) >> lift) * __int128(std::int64_t(b << lift) >> lift);
        const U r = U(full) & mask_of(t.width);
        m.flags &= ~(CF | OF);
        if (full != __int128(std::int64_t(r << lift) >> lift)) m.flags |= CF | OF;
        put(m, t.dst.reg, t.width, r);
        break;
      }
      case T::Alu: case T::Inc: case T::Dec: {
        const bool compare = t.kind == T::Alu && (t.op == T::Cmp || t.op == T::Test);
        if (!load(t.dst, t.width, a)) return leave(here, o::Memory);
        if (t.kind == T::Alu) { if (!load(t.src, t.width, b)) return leave(here, o::Memory); }
        else b = 1;
        if (!compare && !can_write(t.dst, t.width)) return leave(here, o::Memory);
        const T::Op op = t.kind == T::Inc ? T::Add : t.kind == T::Dec ? T::Sub : t.op;
        const U r = arithmetic(m, op, t.kind, a, b, t.width);
        if (!compare) save(t.dst, t.width, r);
        break;
      }
      case T::Jcc: case T::Jmp: {
        ++m.steps;
        if (t.kind == T::Jcc && !condition(t.cond, m.flags)) { ++pc; continue; }
        if (t.target == kOutBefore || t.target == kOutAfter) return leave(p.address(t.target), o::Left);
        if (unsigned(t.target) <= pc && m.steps >= limit) return leave(p.address(t.target), o::Budget);
        pc = unsigned(t.target);
        continue;
      }
    }
    ++m.steps;
    ++pc;
  }
}

// ---- generador ----
struct Generator {
  std::mt19937_64 rng;
  explicit Generator(U seed) : rng(seed) {}
  unsigned pick(unsigned n) { return unsigned(rng() % n); }
  bool chance(unsigned percent) { return pick(100) < percent; }

  static constexpr unsigned pointers[] = {3, 6, 7, 12}, indexes[] = {1, 9}, data[] = {0, 2, 8, 10, 11, 13, 14, 5};
  unsigned data_reg() { return data[pick(8)]; }
  unsigned width() { const unsigned r = pick(12); return r < 5 ? 8 : r < 8 ? 4 : r < 10 ? 1 : 2; }

  Arg reg(unsigned r) { Arg a; a.type = Arg::Reg; a.reg = r; return a; }
  Arg immediate(U v) { Arg a; a.type = Arg::Imm; a.imm = v; return a; }
  Arg memory() {
    Arg a; a.type = Arg::Mem;
    if (chance(8)) { a.rip = true; a.disp = std::int64_t(kBase + 64 + pick(2000)); return a; }
    a.base = pointers[pick(4)];
    if (chance(40)) { a.index = indexes[pick(2)]; a.scale = pick(4); }
    a.disp = chance(30) ? 0 : chance(80) ? std::int64_t(pick(120)) - 40 : std::int64_t(pick(3000)) - 500;
    return a;
  }

  // De vez en cuando, un operando de un byte pasa a AH o DH (sin REX en la instrucción).
  void maybe_high(T& t) {
    if (t.width != 1 || !chance(25)) return;
    auto low = [](const Arg& a) {
      if (a.type == Arg::Reg) return a.reg < 4;
      if (a.type == Arg::Mem) return (a.base == 16 || a.base < 8) && (a.index == 16 || a.index < 8);
      return true;
    };
    if (!low(t.dst) || !low(t.src)) return;
    if (t.dst.type == Arg::Reg && (t.dst.reg == 0 || t.dst.reg == 2) && chance(60)) t.dst.high = true;
    if (t.src.type == Arg::Reg && t.src.reg < 4 && chance(50)) t.src.high = true;
    // Sin REX, los registros 4..7 de un byte no existen como SPL..DIL.
  }
  T body() {
    T t = body_raw();
    const bool byte_reg_use = t.width == 1 || ((t.kind == T::Movzx || t.kind == T::Movsx) && t.source_width == 1);
    if (byte_reg_use && (t.kind == T::Alu || t.kind == T::Mov || t.kind == T::Not || t.kind == T::Neg ||
                         t.kind == T::Inc || t.kind == T::Dec || t.kind == T::Shift)) maybe_high(t);
    if (t.kind == T::Alu && t.src.type == Arg::Imm && t.dst.type == Arg::Reg && t.dst.reg == 0 && !t.dst.high && chance(50)) {
      t.acc = true;
      if (t.width != 1) { t.imm32 = true; if (t.width == 2) t.src.imm = U(std::int64_t(std::int16_t(t.src.imm))); }
    }
    return t;
  }
  T body_raw() {
    T t;
    t.width = width();
    const unsigned r = pick(100);
    if (r < 26) {
      t.kind = T::Alu;
      static const T::Op ops[] = {T::Add, T::Or, T::And, T::Sub, T::Xor, T::Cmp, T::Test};
      t.op = ops[pick(7)];
      const unsigned form = pick(10);
      if (form < 4) { t.dst = reg(data_reg()); t.src = reg(chance(80) ? data_reg() : pointers[pick(4)]); t.rel32 = chance(50); }
      else if (form < 6) {
        t.dst = reg(data_reg());
        t.imm32 = chance(30);
        t.src = immediate(t.width == 1 || !t.imm32 ? U(std::int64_t(std::int8_t(rng()))) : t.width == 2 ? U(std::int64_t(std::int16_t(rng()))) : U(std::int64_t(std::int32_t(rng()))));
      } else if (form < 8 && t.op != T::Test) { t.dst = reg(data_reg()); t.src = memory(); }
      else if (form < 9) { t.dst = memory(); t.src = reg(data_reg()); }
      else { t.dst = memory(); t.imm32 = chance(30); t.src = immediate(t.width == 1 || !t.imm32 ? U(std::int64_t(std::int8_t(rng()))) : t.width == 2 ? U(std::int64_t(std::int16_t(rng()))) : U(std::int64_t(std::int32_t(rng())))); }
      if (t.op == T::Test && t.src.type == Arg::Imm) t.imm32 = true;
    } else if (r < 44) {
      t.kind = T::Mov;
      const unsigned form = pick(10);
      if (form < 3) { t.dst = reg(data_reg()); t.src = reg(chance(70) ? data_reg() : indexes[pick(2)]); t.rel32 = chance(50); }
      else if (form < 6) { t.dst = reg(data_reg()); t.src = memory(); }
      else if (form < 8) { t.dst = memory(); t.src = reg(data_reg()); }
      else if (form < 9) { t.dst = reg(data_reg()); t.imm32 = chance(50); t.src = immediate(t.width == 8 && t.imm32 ? rng() : t.width == 1 ? U(rng() & 255) : t.width == 2 ? U(rng() & 0xffff) : t.imm32 ? U(std::uint32_t(rng())) : U(std::int64_t(std::int32_t(rng())))); }
      else { t.dst = memory(); t.src = immediate(t.width == 1 ? U(rng() & 255) : t.width == 2 ? U(rng() & 0xffff) : U(std::int64_t(std::int32_t(rng())))); }
    } else if (r < 52) {
      t.kind = chance(60) ? T::Movzx : T::Movsx;
      t.width = chance(50) ? 8 : 4;
      t.source_width = chance(70) ? 1 : 2;
      if (t.kind == T::Movsx && chance(25)) { t.source_width = 4; t.width = 8; }
      t.dst = reg(data_reg());
      t.src = chance(60) ? memory() : reg(data_reg());
      if (t.kind == T::Movsx && chance(12)) {        // cdqe / cwde
        t.acc = true; t.dst = reg(0); t.src = reg(0);
        t.width = chance(50) ? 8 : 4; t.source_width = t.width == 8 ? 4 : 2;
      } else if (t.source_width == 1 && t.src.type == Arg::Reg && chance(25) && t.dst.reg < 8 && t.width == 4) {
        t.src = reg(chance(50) ? 0 : 2); t.src.high = true;
      }
    } else if (r < 62) {
      t.kind = T::Lea; t.width = chance(75) ? 8 : 4;
      if (chance(45)) {           // mover un puntero o un índice poco a poco
        const unsigned p = chance(70) ? pointers[pick(4)] : indexes[pick(2)];
        t.dst = reg(p); t.src.type = Arg::Mem; t.src.base = p; t.src.disp = std::int64_t(pick(17)) - 4; t.width = 8;
      } else { t.dst = reg(data_reg()); t.src = memory(); t.src.rip = false; if (t.src.base == 16) t.src.base = 3; }
    } else if (r < 72) {
      t.kind = chance(50) ? T::Inc : T::Dec;
      t.dst = chance(25) ? memory() : reg(chance(60) ? data_reg() : chance(50) ? pointers[pick(4)] : indexes[pick(2)]);
      if (t.dst.type == Arg::Reg && t.dst.reg != 0 && t.dst.reg != 2 && t.dst.reg != 8 && t.dst.reg != 10 &&
          t.dst.reg != 11 && t.dst.reg != 13 && t.dst.reg != 14 && t.dst.reg != 5) t.width = 8;
    } else if (r < 75) {
      t.kind = T::Mul; t.width = chance(60) ? 8 : 4;
      t.dst = reg(data_reg());
      t.src = chance(30) ? memory() : reg(data_reg());
      if (chance(50)) { t.three = true; t.imm32 = chance(30); t.imm3 = U(std::int64_t(t.imm32 ? std::int32_t(rng()) : std::int8_t(rng()))); }
    } else if (r < 78) {
      t.kind = chance(50) ? T::Not : T::Neg; t.dst = reg(data_reg());
    } else if (r < 88) {
      t.kind = T::Shift;
      static const T::Op ops[] = {T::Shl, T::Shr, T::Sar};
      t.op = ops[pick(3)];
      t.dst = reg(data_reg());
      t.src = immediate(1 + pick(8 * t.width - 1));
      if (chance(25)) { t.src.imm = 1; t.imm32 = chance(50); }
    } else if (r < 94) {
      // mantener un índice pequeño
      t.kind = T::Alu; t.op = T::And; t.width = 8; t.dst = reg(indexes[pick(2)]); t.src = immediate(0x3f); t.imm32 = chance(30);
    } else t.kind = T::Nop;
    return t;
  }

  static bool sets(const T& t) { return t.kind == T::Alu || t.kind == T::Inc || t.kind == T::Dec || t.kind == T::Neg || t.kind == T::Shift || t.kind == T::Mul; }

  Program program(bool allow_incdec) {
    Program p;
    const unsigned n = 3 + pick(22);
    for (unsigned k = 0; k < n; ++k) {
      T t = body();
      if (!allow_incdec && (t.kind == T::Inc || t.kind == T::Dec)) { t = T{}; t.kind = T::Nop; }
      p.ins.push_back(t);
      // Tras una instrucción que fija banderas, a veces una rama.
      if (sets(t) && chance(35) && k + 2 < n) {
        T j; j.kind = T::Jcc;
        static const unsigned conds[] = {4, 5, 8, 9, 12, 13, 14, 15, 2, 3, 6, 7, 0, 1};
        j.cond = conds[pick(14)];
        j.rel32 = chance(20);
        const unsigned where = pick(10);
        j.target = where < 6 ? -2 : where < 8 ? kOutAfter : kOutBefore;   // -2: se fija abajo, hacia adelante
        p.ins.push_back(j);
      }
    }
    // Cola: contador y arista hacia atrás.
    T tail; tail.width = chance(70) ? 8 : 4;
    const unsigned form = pick(3);
    if (form == 0 && allow_incdec) { tail.kind = T::Dec; tail.dst = reg(15); }
    else if (form == 1) { tail.kind = T::Alu; tail.op = T::Sub; tail.dst = reg(15); tail.src = immediate(1); }
    else { tail.kind = T::Alu; tail.op = T::Cmp; tail.dst = reg(pointers[pick(4)]); tail.src = reg(4); tail.width = 8; }
    p.ins.push_back(tail);
    T back; back.kind = T::Jcc; back.cond = form == 2 ? 2 : 5; back.rel32 = chance(30); back.target = 0;
    p.ins.push_back(back);
    for (unsigned k = 0; k < p.ins.size(); ++k) {
      T& t = p.ins[k];
      if (t.kind == T::Jcc && t.target == -2) t.target = int(k + 1 + pick(unsigned(p.ins.size() - k - 1)));
      if (t.kind == T::Jcc && t.target >= 0 && t.target < 1000 && unsigned(t.target) == k) t.target = int(k + 1);
    }
    return p;
  }
};

int main(int argc, char** argv) {
  const U seeds = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 20000;
  U compiled = 0, rejected = 0, runs = 0, differences = 0, steps = 0, exits[3] = {0, 0, 0}, flag_checks = 0;
  U reject_flags = 0, reject_other = 0;
  for (U seed = 1; seed <= seeds; ++seed) {
    Generator g(seed * 0x9e3779b97f4a7c15ULL + 7);
    Program p = g.program(seed % 3 != 0);
    if (!p.encode() || p.bytes.size() > o::Decoder::kMaxBytes) continue;
    o::Region region;
    if (!region.compile(p.bytes.data(), unsigned(p.bytes.size()), kHead)) {
      ++rejected;
      if (std::strstr(region.reject, "NZCV") || std::strstr(region.reject, "inc/dec")) ++reject_flags;
      else { ++reject_other; if (reject_other <= 5) std::printf("RECHAZO seed=%" PRIu64 " %s\n", seed, region.reject); }
      continue;
    }
    ++compiled;
    if (region.decoder.count != p.ins.size()) { ++differences; std::printf("DECODE seed=%" PRIu64 " %u != %zu\n", seed, region.decoder.count, p.ins.size()); continue; }
#ifdef COSMIC_ORBITA_NATIVE
    for (unsigned trial = 0; trial < 4; ++trial) {
      Run expected;
      for (auto& byte : expected.memory.bytes) byte = std::uint8_t(g.rng());
      for (unsigned r = 0; r < 16; ++r) expected.machine.regs[r] = g.chance(15) ? g.rng() % 5 : g.rng();
      for (unsigned r : Generator::pointers) expected.machine.regs[r] = kBase + 2048 + g.pick(unsigned(kSize - 8192));
      if (g.chance(12)) expected.machine.regs[Generator::pointers[g.pick(4)]] = kBase + kReadOnly - 64 + g.pick(128);
      if (g.chance(6)) expected.machine.regs[Generator::pointers[g.pick(4)]] = g.rng();
      for (unsigned r : Generator::indexes) expected.machine.regs[r] = g.pick(64);
      expected.machine.regs[15] = 1 + g.pick(400);
      expected.machine.regs[4] = expected.machine.regs[Generator::pointers[g.pick(4)]] + g.pick(600);
      expected.machine.flags = 2 | (g.rng() & (CF | PF | AF | ZF | SF | OF));
      const U limit = 1 + g.pick(g.chance(50) ? 60 : 4000);
      Run actual = expected;
      const U before = expected.machine.flags;
      reference(p, expected, limit);

      o::State state{};
      std::memcpy(state.regs, actual.machine.regs, sizeof state.regs);
      state.rip = kHead; state.limit = limit; state.carry = before & CF; state.overflow = (before & OF) ? 1 : 0;
      state.context = &actual.memory; state.read = &Memory::read; state.write = &Memory::write;
      region.run(state);
      const U flags = o::materialize_flags(state, before);
      const Machine& e = expected.machine;
      const bool touched = state.flag_kind != 0 || state.arith_kind != 0 || state.eager != 0;
      const U mask = CF | PF | AF | ZF | SF | OF;
      bool same = std::memcmp(state.regs, e.regs, sizeof state.regs) == 0 && state.rip == e.rip &&
          state.steps == e.steps && state.exit_reason == e.exit && actual.memory.bytes == expected.memory.bytes &&
          ((flags ^ e.flags) & mask) == 0;
      ++runs; steps += state.steps; ++exits[state.exit_reason < 3 ? state.exit_reason : 0]; flag_checks += touched;
      if (!same) {
        ++differences;
        if (differences <= 6) {
          std::printf("DIFERENCIA seed=%" PRIu64 " trial=%u rip %" PRIx64 "/%" PRIx64 " pasos %" PRIu64 "/%" PRIu64
                      " salida %" PRIu64 "/%" PRIu64 " banderas %" PRIx64 "/%" PRIx64 " mascara %" PRIx64 " mem=%d\n",
                      seed, trial, state.rip, e.rip, state.steps, e.steps, state.exit_reason, e.exit,
                      flags, e.flags, mask, int(actual.memory.bytes == expected.memory.bytes));
          for (unsigned r = 0; r < 16; ++r)
            if (state.regs[r] != e.regs[r]) std::printf("   r%u %" PRIx64 " / %" PRIx64 "\n", r, state.regs[r], e.regs[r]);
          std::printf("   bytes:");
          for (auto byte : p.bytes) std::printf(" %02x", byte);
          std::printf("\n");
        }
      }
    }
#endif
  }
  std::printf("ORBITA_ORACULO programas=%" PRIu64 " compilados=%" PRIu64 " rechazados=%" PRIu64 " (banderas=%" PRIu64
              " otros=%" PRIu64 ") corridas=%" PRIu64 " pasos=%" PRIu64 " salidas[presupuesto,fuera,memoria]=%" PRIu64
              ",%" PRIu64 ",%" PRIu64 " con_banderas=%" PRIu64 " DIFERENCIAS=%" PRIu64 "\n",
              seeds, compiled, rejected, reject_flags, reject_other, runs, steps, exits[0], exits[1], exits[2],
              flag_checks, differences);
  return differences ? 1 : 0;
}
