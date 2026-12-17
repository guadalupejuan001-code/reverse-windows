#pragma once
// Órbita: traductor propio de regiones x86-64 -> ARM64.
//
// Hay dos clases de región:
//   - Bucle: todos los bytes entre la cabeza y el salto hacia atrás, con sus
//     ramas internas y sus accesos a memoria. Gira sin volver al despachador.
//   - Trayectoria: código cualquiera desde un RIP hasta el primer punto que
//     Órbita no toma (una llamada, una instrucción que no conoce, un salto hacia
//     atrás que primero deben ver las leyes). Incluye pila, RET y saltos
//     indirectos. No tiene aristas hacia atrás.
// Órbita compila la región como un solo circuito nativo. Sale solo por tres motivos: el invitado abandona la región, se agota el
// presupuesto del turno en una arista hacia atrás, o la memoria se niega (fallo
// de página, E/S, código que se modifica). En ese último caso el estado queda
// exactamente antes de la instrucción y el intérprete la repite.
//
// Las banderas x86 no se calculan dentro de la órbita: cada instrucción que las
// escribe deja un registro (operación, ancho, operandos, resultado) y quien
// recibe la salida las materializa. Dentro, los saltos condicionales usan NZCV.
//
// Este archivo no depende del procesador virtual: recibe la memoria por dos
// funciones. Así el oráculo puede probarlo contra una referencia independiente.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__aarch64__) && defined(__linux__)
#define COSMIC_ORBITA_NATIVE 1
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace cosmic_pc::orbita {

enum class Flag : std::uint8_t { None, Add, Sub, Logic, Inc, Dec, Shl, Shr, Sar, Mul };
// Called y CalledIndirect: salió por un CALL (directo o indirecto); scratch[2] = su RIP, scratch[1] = el de retorno.
enum Exit : std::uint64_t { Budget = 0, Left = 1, Memory = 2, Called = 3, CalledIndirect = 4 };

struct State {
  std::uint64_t regs[16];
  std::uint64_t rip;
  std::uint64_t steps;        // sale: instrucciones retiradas
  std::uint64_t limit;        // entra: en una arista hacia atrás, parar si steps >= limit
  // Banderas. x86 no reescribe todas en cada instrucción (las lógicas conservan
  // AF, INC/DEC conservan CF, un desplazamiento de más de un bit conserva OF,
  // IMUL solo toca CF y OF), así que la órbita deja:
  //   - el último registro aritmético (suma, resta, comparación, NEG, INC, DEC),
  //   - el último registro lógico o de desplazamiento,
  //   - cuál de los dos fue el más reciente,
  //   - y CF u OF ya calculados cuando la región tiene instrucciones que los conservan.
  std::uint64_t arith_lhs, arith_rhs, arith_result, arith_kind;   // kind: Flag | ancho<<8; 0 = ninguno
  std::uint64_t flag_lhs, flag_rhs, flag_result;                  // lógico: resultado; desplazamiento: valor, cuenta, resultado
  std::uint64_t flag_kind;    // el más reciente de los dos; 0 = la órbita no tocó SF/ZF/PF
  std::uint64_t carry;        // entra: CF; sale: CF si la región lo lleva al día
  std::uint64_t overflow;     // entra: OF; sale: OF si la región lo lleva al día
  std::uint64_t eager;        // sale: bit 0 = carry vale, bit 1 = overflow vale
  std::uint64_t flags;        // entra: EFLAGS del invitado, para condiciones que leen lo de antes de la región
  std::uint64_t rip_next;     // de uso interno: destino de un CALL mientras se escribe el retorno
  std::uint64_t scratch[4];
  void* context;
  int (*read)(void*, std::uint64_t linear, std::uint64_t bytes, std::uint64_t* value);
  int (*write)(void*, std::uint64_t linear, std::uint64_t bytes, std::uint64_t value);
  std::uint64_t exit_reason;
};

struct Operand {
  enum Type : std::uint8_t { None, Reg, Mem, Imm } type = None;
  std::uint8_t reg = 0, base = 16, index = 16, scale = 0;   // 16 = ausente
  bool absolute = false;                                      // RIP-relativo ya resuelto
  bool high = false;                                          // AH, CH, DH o BH
  std::uint8_t segment = 0;                                   // 0 = el normal, 1 = FS, 2 = GS, 3 = pila
  std::int64_t disp = 0;
  std::uint64_t imm = 0;
};

struct Ins {
  enum Kind : std::uint8_t {
    Mov, Movzx, Movsx, Lea, Alu, Inc, Dec, Not, Neg, Shift, Mul, Cmov, Setcc, Jcc, Jmp, Nop,
    Push, Pop, Ret, JmpInd, Call, CallInd, Leave, Cdq, Xchg
  } kind = Nop;
  enum Op : std::uint8_t { Add, Or, And, Sub, Xor, Cmp, Test, Shl, Shr, Sar } op = Add;
  std::uint8_t width = 8, source_width = 0, cond = 0;
  std::uint16_t begin = 0, end = 0;
  Operand dst, src;
  std::uint64_t target = 0;   // destino absoluto de Jcc/Jmp
  bool three = false;         // IMUL r, r/m, inmediato (el inmediato va en imm3)
  std::uint64_t imm3 = 0;
  bool writes_flags() const noexcept {
    return kind == Alu || kind == Inc || kind == Dec || kind == Neg || kind == Shift || kind == Mul;
  }
  bool memory() const noexcept {
    return dst.type == Operand::Mem || (src.type == Operand::Mem && kind != Lea) || kind == Push || kind == Pop ||
        kind == Ret || kind == Call || kind == CallInd || kind == Leave;
  }
  bool branch() const noexcept { return kind == Jcc || kind == Jmp; }
  bool terminator() const noexcept { return kind == Jmp || kind == Ret || kind == JmpInd || kind == Call || kind == CallInd; }
  bool stack() const noexcept { return kind == Push || kind == Pop || kind == Ret || kind == Call || kind == CallInd || kind == Leave; }
  bool reads_flags() const noexcept { return kind == Jcc || kind == Cmov || kind == Setcc; }
};

// ---------------------------------------------------------------------------
// Decodificador propio: solo el subconjunto que Órbita emite. Lo demás rechaza
// la región entera y el bucle sigue por las rutas de siempre.
class Decoder {
 public:
  static constexpr unsigned kMaxBytes = 256, kMaxIns = 80;
  std::array<Ins, kMaxIns> ins{};
  unsigned count = 0, length = 0;
  std::uint64_t head = 0;
  const char* reject = "";
  // Por qué terminó una trayectoria y en qué byte: para saber qué falta por cubrir.
  enum Stop : std::uint8_t { Unknown, Backward, Flags, Limit, End };
  Stop stop = End;
  unsigned stop_at = 0;
  // Las llamadas tienen ganchos en el procesador virtual (el códec, el WIM);
  // cuando están armados, las ejecuta el intérprete y la trayectoria para antes.
  bool allow_calls = true;

  bool decode(const std::uint8_t* code, unsigned bytes, std::uint64_t head_rip) noexcept {
    count = 0; length = bytes; head = head_rip; reject = "";
    // Un bucle con una llamada dentro saldría del circuito en cada vuelta: no es un bucle para Órbita.
    struct Calls { bool& flag; bool saved; ~Calls() { flag = saved; } } calls{allow_calls, allow_calls};
    allow_calls = false;
    if (bytes < 2 || bytes > kMaxBytes) return fail("tamaño");
    unsigned at = 0;
    while (at < bytes) {
      if (count == kMaxIns) return fail("demasiadas instrucciones");
      Ins& i = ins[count];
      i = Ins{};
      i.begin = std::uint16_t(at);
      if (!one(code, bytes, at, i)) return false;
      i.end = std::uint16_t(at);
      ++count;
    }
    if (at != bytes) return fail("corte");
    const Ins& last = ins[count - 1];
    if (!last.branch() || last.target > head + last.begin || last.target < head) return fail("sin arista hacia atrás");
    for (unsigned k = 0; k < count; ++k) {
      const Ins& i = ins[k];
      if (!i.branch() || i.target < head || i.target >= head + bytes) continue;
      if (index_at(unsigned(i.target - head)) == count) return fail("salto a media instrucción");
    }
    return true;
  }
  // Trayectoria: decodifica desde head hasta el primer punto que Órbita no toma.
  // Lo que no conoce no rechaza la región: la corta ahí y el intérprete sigue.
  // Un salto directo hacia atrás tampoco entra: las leyes lo reconocen cuando lo
  // ejecuta el intérprete, y deben verlo antes que nadie.
  bool decode_trace(const std::uint8_t* code, unsigned bytes, std::uint64_t head_rip) noexcept {
    count = 0; length = 0; head = head_rip; reject = "";
    if (bytes > kMaxBytes) bytes = kMaxBytes;
    unsigned at = 0;
    stop = Limit;
    while (at < bytes && count < kMaxIns) {
      Ins& i = ins[count];
      i = Ins{};
      i.begin = std::uint16_t(at);
      unsigned next = at;
      if (!one(code, bytes, next, i)) { stop = Unknown; break; }
      if (i.branch() && i.target <= head + at) { reject = "arista hacia atrás"; stop = Backward; break; }
      i.end = std::uint16_t(next);
      at = next;
      ++count;
      if (i.terminator()) { stop = End; break; }
    }
    length = at;
    stop_at = at;
    if (!count) return false;
    reject = "";
    return true;
  }
  void truncate(unsigned keep) noexcept { count = keep; length = ins[keep].begin; stop = Flags; stop_at = length; }
  unsigned index_at(unsigned offset) const noexcept {
    for (unsigned k = 0; k < count; ++k) if (ins[k].begin == offset) return k;
    return count;
  }
  // Índice de la instrucción que empieza en target, o count si cae fuera.
  unsigned index_of(std::uint64_t target) const noexcept {
    if (target < head || target >= head + length) return count;
    return index_at(unsigned(target - head));
  }

 private:
  bool fail(const char* why) noexcept { reject = why; return false; }

  static std::uint64_t le(const std::uint8_t* p, unsigned n) noexcept {
    std::uint64_t v = 0;
    for (unsigned k = 0; k < n; ++k) v |= std::uint64_t(p[k]) << (8 * k);
    return v;
  }
  static std::int64_t sx(std::uint64_t v, unsigned n) noexcept {
    const unsigned shift = 64 - 8 * n;
    return std::int64_t(v << shift) >> shift;
  }

  struct ModRm { Operand rm; unsigned reg = 0; bool rip_relative = false; std::int64_t rip_disp = 0; };

  bool modrm(const std::uint8_t* code, unsigned bytes, unsigned& at, unsigned rex, ModRm& out) noexcept {
    if (at >= bytes) return fail("modrm");
    const unsigned m = code[at++];
    const unsigned mod = m >> 6;
    out.reg = ((m >> 3) & 7) | ((rex & 4) ? 8 : 0);
    unsigned rm = m & 7;
    if (mod == 3) {
      out.rm.type = Operand::Reg;
      out.rm.reg = std::uint8_t(rm | ((rex & 1) ? 8 : 0));
      return true;
    }
    out.rm.type = Operand::Mem;
    unsigned disp_bytes = mod == 1 ? 1 : mod == 2 ? 4 : 0;
    if (rm == 4) {
      if (at >= bytes) return fail("sib");
      const unsigned sib = code[at++];
      const unsigned index = ((sib >> 3) & 7) | ((rex & 2) ? 8 : 0);
      const unsigned base = (sib & 7) | ((rex & 1) ? 8 : 0);
      out.rm.scale = std::uint8_t(sib >> 6);
      if (index != 4) out.rm.index = std::uint8_t(index);
      if ((sib & 7) == 5 && mod == 0) disp_bytes = 4;
      else out.rm.base = std::uint8_t(base);
    } else if (rm == 5 && mod == 0) {
      out.rip_relative = true;
      disp_bytes = 4;
    } else {
      out.rm.base = std::uint8_t(rm | ((rex & 1) ? 8 : 0));
    }
    if (disp_bytes) {
      if (at + disp_bytes > bytes) return fail("desplazamiento");
      const auto d = sx(le(code + at, disp_bytes), disp_bytes);
      at += disp_bytes;
      if (out.rip_relative) out.rip_disp = d; else out.rm.disp = d;
    }
    return true;
  }

  static Operand reg_operand(unsigned r) noexcept {
    Operand o; o.type = Operand::Reg; o.reg = std::uint8_t(r); return o;
  }
 public:
  static Operand stack_pointer() noexcept { return reg_operand(4); }
  static Operand frame_pointer(unsigned r = 5) noexcept { return reg_operand(r); }
 private:
  static Operand imm_operand(std::uint64_t v) noexcept {
    Operand o; o.type = Operand::Imm; o.imm = v; return o;
  }

  bool one(const std::uint8_t* code, unsigned bytes, unsigned& at, Ins& i) noexcept {
    unsigned rex = 0;
    bool has_rex = false, word = false, padding = false, repeat = false;
    std::uint8_t segment = 0;
    std::uint8_t op = code[at];
    for (unsigned prefixes = 0;; ++prefixes) {
      if (op == 0x66 && !word) word = true;
      else if ((op == 0x64 || op == 0x65) && !segment) segment = op == 0x64 ? 1 : 2;
      else if (op == 0x2e && !padding) padding = true;      // solo en los NOP de relleno
      else if (op == 0xf3 && !repeat) repeat = true;        // solo REP RET y ENDBR64
      else break;
      if (prefixes == 3 || ++at >= bytes) return fail("prefijo");
      op = code[at];
    }
    switch (op) {
      case 0x66: case 0x67: case 0xf0: case 0xf2: case 0xf3:
      case 0x2e: case 0x36: case 0x3e: case 0x26: case 0x64: case 0x65:
        return fail("prefijo");
      default: break;
    }
    if ((op & 0xf0) == 0x40) {
      rex = op & 15; has_rex = true;
      if (++at >= bytes) return fail("rex");
      op = code[at];
    }
    if (++at > bytes) return fail("corte");
    const unsigned wide = (rex & 8) ? 8 : word ? 2 : 4;
    const unsigned wide_imm = wide == 2 ? 2 : 4;
    ModRm m;
    bool need_rip = false;
    // Sin REX, los códigos 4..7 de un registro de un byte son AH, CH, DH, BH.
    auto byte_reg = [&](Operand& o) {
      if (o.type == Operand::Reg && !has_rex && o.reg >= 4 && o.reg < 8) { o.reg = std::uint8_t(o.reg - 4); o.high = true; }
    };
    auto imm = [&](unsigned n, std::uint64_t& v) {
      if (at + n > bytes) return false;
      v = std::uint64_t(sx(le(code + at, n), n)); at += n; return true;
    };

    if (op < 0x40 && (op & 7) < 4) {
      const unsigned family = op >> 3;
      static constexpr Ins::Op map[8] = {Ins::Add, Ins::Or, Ins::Add, Ins::Add, Ins::And, Ins::Sub, Ins::Xor, Ins::Cmp};
      if (family == 2 || family == 3) return fail("adc/sbb");
      if (!modrm(code, bytes, at, rex, m)) return false;
      i.kind = Ins::Alu; i.op = map[family];
      i.width = (op & 1) ? std::uint8_t(wide) : 1;
      if (op & 2) { i.dst = reg_operand(m.reg); i.src = m.rm; }
      else { i.dst = m.rm; i.src = reg_operand(m.reg); }
      need_rip = m.rip_relative;
    } else if (op < 0x40 && (op & 6) == 4) {
      // Formas cortas con el acumulador: op AL/eAX, inmediato.
      const unsigned family = op >> 3;
      static constexpr Ins::Op map[8] = {Ins::Add, Ins::Or, Ins::Add, Ins::Add, Ins::And, Ins::Sub, Ins::Xor, Ins::Cmp};
      if (family == 2 || family == 3) return fail("adc/sbb");
      i.kind = Ins::Alu; i.op = map[family];
      i.width = (op & 1) ? std::uint8_t(wide) : 1;
      std::uint64_t v = 0;
      if (!imm((op & 1) ? wide_imm : 1, v)) return fail("inmediato");
      i.dst = reg_operand(0); i.src = imm_operand(v);
      has_rex = true;      // AL, nunca AH
    } else if (op == 0xa8 || op == 0xa9) {
      i.kind = Ins::Alu; i.op = Ins::Test; i.width = op == 0xa9 ? std::uint8_t(wide) : 1;
      std::uint64_t v = 0;
      if (!imm(op == 0xa9 ? wide_imm : 1, v)) return fail("inmediato");
      i.dst = reg_operand(0); i.src = imm_operand(v);
      has_rex = true;
    } else if (op == 0x98) {
      if (word) return fail("cbw");
      i.kind = Ins::Movsx; i.width = std::uint8_t(wide); i.source_width = wide == 8 ? 4 : 2;
      i.dst = reg_operand(0); i.src = reg_operand(0);
    } else if (op == 0x69 || op == 0x6b) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      if (wide == 2) return fail("imul de 16 bits");
      i.kind = Ins::Mul; i.width = std::uint8_t(wide); i.three = true;
      if (!imm(op == 0x69 ? 4 : 1, i.imm3)) return fail("inmediato");
      i.dst = reg_operand(m.reg); i.src = m.rm;
      need_rip = m.rip_relative;
    } else if (op == 0x80 || op == 0x81 || op == 0x83) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      const unsigned family = m.reg & 7;
      static constexpr Ins::Op map[8] = {Ins::Add, Ins::Or, Ins::Add, Ins::Add, Ins::And, Ins::Sub, Ins::Xor, Ins::Cmp};
      if (family == 2 || family == 3) return fail("adc/sbb");
      i.kind = Ins::Alu; i.op = map[family];
      i.width = op == 0x80 ? 1 : std::uint8_t(wide);
      std::uint64_t v = 0;
      if (!imm(op == 0x81 ? wide_imm : 1, v)) return fail("inmediato");
      i.dst = m.rm; i.src = imm_operand(v);
      need_rip = m.rip_relative;
    } else if (op == 0x84 || op == 0x85) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      i.kind = Ins::Alu; i.op = Ins::Test; i.width = op == 0x85 ? std::uint8_t(wide) : 1;
      i.dst = m.rm; i.src = reg_operand(m.reg);
      need_rip = m.rip_relative;
    } else if (op == 0xf6 || op == 0xf7) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      const unsigned digit = m.reg & 7;
      i.width = op == 0xf7 ? std::uint8_t(wide) : 1;
      i.dst = m.rm;
      if (digit == 0) {
        std::uint64_t v = 0;
        if (!imm(op == 0xf7 ? wide_imm : 1, v)) return fail("inmediato");
        i.kind = Ins::Alu; i.op = Ins::Test; i.src = imm_operand(v);
      } else if ((digit == 2 || digit == 3) && m.rm.type == Operand::Reg) {
        i.kind = digit == 2 ? Ins::Not : Ins::Neg;
      } else return fail("grupo 3");
      need_rip = m.rip_relative;
    } else if (op >= 0x88 && op <= 0x8b) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      i.kind = Ins::Mov; i.width = (op & 1) ? std::uint8_t(wide) : 1;
      if (op & 2) { i.dst = reg_operand(m.reg); i.src = m.rm; }
      else { i.dst = m.rm; i.src = reg_operand(m.reg); }
      need_rip = m.rip_relative;
    } else if (op == 0xc6 || op == 0xc7) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      if (m.reg & 7) return fail("grupo 11");
      i.kind = Ins::Mov; i.width = op == 0xc7 ? std::uint8_t(wide) : 1;
      std::uint64_t v = 0;
      if (!imm(op == 0xc7 ? wide_imm : 1, v)) return fail("inmediato");
      i.dst = m.rm; i.src = imm_operand(v);
      need_rip = m.rip_relative;
    } else if (op >= 0xb8 && op <= 0xbf) {
      i.kind = Ins::Mov; i.width = std::uint8_t(wide);
      const unsigned n = wide;
      if (at + n > bytes) return fail("inmediato");
      i.dst = reg_operand((op & 7) | ((rex & 1) ? 8 : 0));
      i.src = imm_operand(le(code + at, n));
      at += n;
    } else if (op == 0x8d) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      if (m.rm.type != Operand::Mem || wide == 2) return fail("lea");
      i.kind = Ins::Lea; i.width = std::uint8_t(wide);
      i.dst = reg_operand(m.reg); i.src = m.rm;
      need_rip = m.rip_relative;
    } else if (op == 0x63) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      if (word) return fail("movsxd de 16 bits");
      i.dst = reg_operand(m.reg); i.src = m.rm;
      if (rex & 8) { i.kind = Ins::Movsx; i.width = 8; i.source_width = 4; }
      else { i.kind = Ins::Mov; i.width = 4; }
      need_rip = m.rip_relative;
    } else if (op == 0xfe || op == 0xff) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      const unsigned digit = m.reg & 7;
      if (op == 0xff && (digit == 2 || digit == 4 || digit == 6)) {
        // CALL, JMP y PUSH r/m64: en 64 bits el operando siempre es de 8 bytes.
        if (word || (digit == 2 && !allow_calls)) return fail("prefijo");
        i.kind = digit == 2 ? Ins::CallInd : digit == 4 ? Ins::JmpInd : Ins::Push; i.width = 8;
        i.src = m.rm;
      } else {
        if (digit > 1) return fail("grupo 5");
        i.kind = digit ? Ins::Dec : Ins::Inc;
        i.width = op == 0xff ? std::uint8_t(wide) : 1;
        i.dst = m.rm; i.src = imm_operand(1);
      }
      need_rip = m.rip_relative;
    } else if (op == 0xc0 || op == 0xc1 || op == 0xd0 || op == 0xd1) {
      if (!modrm(code, bytes, at, rex, m)) return false;
      const unsigned digit = m.reg & 7;
      if (m.rm.type != Operand::Reg || (digit != 4 && digit != 5 && digit != 7)) return fail("desplazamiento");
      i.width = (op & 1) ? std::uint8_t(wide) : 1;
      std::uint64_t v = 1;
      if (op < 0xd0 && !imm(1, v)) return fail("inmediato");
      v &= i.width == 8 ? 63 : 31;
      if (!v || v >= 8u * i.width) return fail("desplazamiento fuera de rango");
      i.kind = Ins::Shift; i.op = digit == 4 ? Ins::Shl : digit == 5 ? Ins::Shr : Ins::Sar;
      i.dst = m.rm; i.src = imm_operand(v);
    } else if (((op & 0xf0) == 0x70 || op == 0xeb || op == 0xe9) && word) {
      return fail("salto con prefijo");
    } else if ((op & 0xf0) == 0x70 || op == 0xeb) {
      std::uint64_t v = 0;
      if (!imm(1, v)) return fail("salto");
      i.kind = op == 0xeb ? Ins::Jmp : Ins::Jcc; i.cond = op & 15;
      i.target = head + at + v;
    } else if (op == 0xe9) {
      std::uint64_t v = 0;
      if (!imm(4, v)) return fail("salto");
      i.kind = Ins::Jmp; i.target = head + at + v;
    } else if (op == 0x90 && !(rex & 1)) {
      i.kind = Ins::Nop;                  // con REX.B es XCHG con R8, no un NOP
    } else if (op >= 0x50 && op <= 0x5f) {
      if (word) return fail("pila de 16 bits");
      const unsigned r = (op & 7) | ((rex & 1) ? 8 : 0);
      i.width = 8;
      if (op < 0x58) { i.kind = Ins::Push; i.src = reg_operand(r); }
      else { i.kind = Ins::Pop; i.dst = reg_operand(r); }
    } else if (op == 0x68 || op == 0x6a) {
      if (word) return fail("pila de 16 bits");
      std::uint64_t v = 0;
      if (!imm(op == 0x68 ? 4 : 1, v)) return fail("inmediato");
      i.kind = Ins::Push; i.width = 8; i.src = imm_operand(v);
    } else if (op == 0xe8) {
      std::uint64_t v = 0;
      if (word || !allow_calls || !imm(4, v)) return fail("call");
      i.kind = Ins::Call; i.width = 8; i.target = head + at + v;
      if (std::uint64_t(std::int64_t(i.target << 16) >> 16) != i.target) return fail("call fuera de rango");
    } else if (op == 0xc9) {
      if (word) return fail("leave de 16 bits");
      i.kind = Ins::Leave; i.width = 8;
    } else if (op == 0x99) {
      if (word) return fail("cwd");
      i.kind = Ins::Cdq; i.width = std::uint8_t(wide);
    } else if (op == 0x87 || (op >= 0x90 && op <= 0x97)) {
      i.kind = Ins::Xchg; i.width = std::uint8_t(wide);
      if (op == 0x87) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        if (m.rm.type != Operand::Reg) return fail("xchg con memoria");
        i.dst = m.rm; i.src = reg_operand(m.reg);
      } else { i.dst = reg_operand(0); i.src = reg_operand((op & 7) | ((rex & 1) ? 8 : 0)); }
    } else if (op == 0xc3 || op == 0xc2) {
      repeat = false;                     // REP RET es un RET
      i.kind = Ins::Ret; i.width = 8;
      if (op == 0xc2) {
        if (at + 2 > bytes) return fail("inmediato");
        i.imm3 = le(code + at, 2); at += 2;
      }
    } else if (op == 0x0f) {
      if (at >= bytes) return fail("0f");
      const std::uint8_t second = code[at++];
      if ((second & 0xf0) == 0x80) {
        if (word) return fail("salto con prefijo");
        std::uint64_t v = 0;
        if (!imm(4, v)) return fail("salto");
        i.kind = Ins::Jcc; i.cond = second & 15; i.target = head + at + v;
      } else if (second == 0xb6 || second == 0xb7 || second == 0xbe || second == 0xbf) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        if (wide == 2) return fail("extensión a 16 bits");
        i.kind = (second & 8) ? Ins::Movsx : Ins::Movzx;
        i.width = std::uint8_t(wide); i.source_width = (second & 1) ? 2 : 1;
        i.dst = reg_operand(m.reg); i.src = m.rm;
        if (i.source_width == 1) byte_reg(i.src);
        need_rip = m.rip_relative;
      } else if ((second & 0xf0) == 0x40) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        if (wide == 2) return fail("cmov de 16 bits");
        i.kind = Ins::Cmov; i.cond = second & 15; i.width = std::uint8_t(wide);
        i.dst = reg_operand(m.reg); i.src = m.rm;
        need_rip = m.rip_relative;
      } else if ((second & 0xf0) == 0x90) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        i.kind = Ins::Setcc; i.cond = second & 15; i.width = 1;
        i.dst = m.rm;
        need_rip = m.rip_relative;
      } else if (second == 0xaf) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        if (wide == 2) return fail("imul de 16 bits");
        i.kind = Ins::Mul; i.width = std::uint8_t(wide);
        i.dst = reg_operand(m.reg); i.src = m.rm;
        need_rip = m.rip_relative;
      } else if (second == 0x1f) {
        if (!modrm(code, bytes, at, rex, m)) return false;
        i.kind = Ins::Nop;
        padding = false;
      } else if (second == 0x1e && repeat && at < bytes && code[at] == 0xfa) {
        ++at; i.kind = Ins::Nop; repeat = false;           // ENDBR64
      } else return fail("0f sin soporte");
    } else return fail("opcode sin soporte");

    if (i.width == 1 && i.kind != Ins::Movzx && i.kind != Ins::Movsx) { byte_reg(i.dst); byte_reg(i.src); }
    if (need_rip) {
      Operand& mem = i.dst.type == Operand::Mem ? i.dst : i.src;
      mem.absolute = true;
      mem.disp = std::int64_t(head + at + std::uint64_t(m.rip_disp));
    }
    if (i.dst.type == Operand::Mem && i.src.type == Operand::Mem) return fail("dos memorias");
    if (padding || repeat) return fail("prefijo");
    if (i.kind == Ins::Nop) return true;
    if (segment) {
      if (i.branch() || i.kind == Ins::Ret || i.kind == Ins::Call) return fail("salto con prefijo");
      if (i.kind != Ins::Lea) {
        if (i.dst.type == Operand::Mem) i.dst.segment = segment;
        if (i.src.type == Operand::Mem) i.src.segment = segment;
      }
    }
    return true;
  }
};

// ---------------------------------------------------------------------------
// Análisis: de dónde vienen las banderas que lee cada salto, y cuáles registros
// de banderas hay que dejar escritos.
enum FlagClass : std::uint8_t { kEntry = 1, kSub = 2, kAdd = 4, kLogic = 8, kIncDec = 16, kShift = 32, kMul = 64 };

inline std::uint8_t flag_class(const Ins& i) noexcept {
  switch (i.kind) {
    case Ins::Alu:
      return (i.op == Ins::Sub || i.op == Ins::Cmp) ? kSub : i.op == Ins::Add ? kAdd : kLogic;
    case Ins::Neg: return kSub;
    case Ins::Inc: case Ins::Dec: return kIncDec;
    case Ins::Shift: return kShift;
    case Ins::Mul: return kMul;
    default: return 0;
  }
}

// Condición ARM64 para una condición x86 según la clase que dejó NZCV; 16 = no se puede.
// 32 = las banderas son las de entrada a la región: se evalúan sobre State::flags.
constexpr unsigned kEntryCondition = 32;
inline unsigned arm_condition(unsigned x86, std::uint8_t classes) noexcept {
  enum { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE };
  if (classes == kEntry) return kEntryCondition;
  if (!classes || (classes & (kEntry | kMul))) return 16;
  auto all = [&](std::uint8_t allowed) { return (classes & ~allowed) == 0; };
  switch (x86) {
    case 4: return EQ;
    case 5: return NE;
    case 8: return MI;
    case 9: return PL;
    case 0: return all(kSub | kAdd | kIncDec) ? VS : 16;
    case 1: return all(kSub | kAdd | kIncDec) ? VC : 16;
    case 12: return all(kSub | kAdd | kLogic | kIncDec) ? LT : 16;
    case 13: return all(kSub | kAdd | kLogic | kIncDec) ? GE : 16;
    case 14: return all(kSub | kAdd | kLogic | kIncDec) ? LE : 16;
    case 15: return all(kSub | kAdd | kLogic | kIncDec) ? GT : 16;
    case 2: return all(kSub) ? LO : all(kAdd) ? HS : 16;
    case 3: return all(kSub) ? HS : all(kAdd) ? LO : 16;
    case 6: return all(kSub) ? LS : all(kLogic) ? EQ : 16;
    case 7: return all(kSub) ? HI : all(kLogic) ? NE : 16;
    default: return 16;   // paridad
  }
}

struct Analysis {
  std::array<std::uint8_t, Decoder::kMaxIns> classes{};   // NZCV al entrar a cada instrucción
  std::array<bool, Decoder::kMaxIns> leader{}, record{};
  bool has_incdec = false, eager_cf = false, eager_of = false;
  const char* reject = "";
  unsigned bad = 0;     // instrucción que no se pudo resolver, para cortar una trayectoria
  static bool arithmetic(const Ins& i) noexcept {
    return i.kind == Ins::Inc || i.kind == Ins::Dec || i.kind == Ins::Neg ||
        (i.kind == Ins::Alu && (i.op == Ins::Add || i.op == Ins::Sub || i.op == Ins::Cmp));
  }

  bool run(const Decoder& d) noexcept {
    const unsigned n = d.count;
    classes.fill(0); leader.fill(false); record.fill(false);
    has_incdec = eager_cf = eager_of = false; reject = "";
    leader[0] = true;
    for (unsigned k = 0; k < n; ++k) {
      const Ins& i = d.ins[k];
      if (i.kind == Ins::Inc || i.kind == Ins::Dec) has_incdec = eager_cf = true;
      if (i.kind == Ins::Mul) eager_cf = eager_of = true;
      if (i.kind == Ins::Shift && i.src.imm > 1) eager_of = true;
      if ((i.branch() || i.terminator()) && k + 1 < n) leader[k + 1] = true;
      if (!i.branch()) continue;
      if (const unsigned to = d.index_of(i.target); to < n) leader[to] = true;
    }
    // Punto fijo hacia adelante sobre el grafo de la región.
    classes[0] = kEntry;
    for (bool changed = true; changed;) {
      changed = false;
      for (unsigned k = 0; k < n; ++k) {
        const Ins& i = d.ins[k];
        const std::uint8_t out = i.writes_flags() ? flag_class(i) : classes[k];
        auto flow = [&](unsigned to) {
          const std::uint8_t merged = classes[to] | out;
          if (merged != classes[to]) { classes[to] = merged; changed = true; }
        };
        if (!i.terminator() && k + 1 < n) flow(k + 1);
        if (i.branch()) if (const unsigned to = d.index_of(i.target); to < n) flow(to);
      }
    }
    for (unsigned k = 0; k < n; ++k)
      if (d.ins[k].reads_flags() && arm_condition(d.ins[k].cond, classes[k]) == 16) {
        reject = "condición sin NZCV válido"; bad = k; return false;
      }
    // Un registro muere si otro lo tapa antes de cualquier salida posible (fin de
    // bloque o instrucción con memoria). A uno aritmético solo lo tapa otro
    // aritmético, porque es la fuente de AF; IMUL no deja registro ni tapa nada.
    for (unsigned k = 0; k < n; ++k) {
      if (!d.ins[k].writes_flags() || d.ins[k].kind == Ins::Mul) continue;
      record[k] = true;
      for (unsigned j = k + 1; j < n && !leader[j]; ++j) {
        if (d.ins[j].memory() || d.ins[j].branch()) break;
        if (!d.ins[j].writes_flags() || d.ins[j].kind == Ins::Mul) continue;
        if (arithmetic(d.ins[j]) || !arithmetic(d.ins[k])) { record[k] = false; break; }
      }
    }
    return true;
  }
};

// ---------------------------------------------------------------------------
// Emisor ARM64.
class Emitter {
 public:
  std::vector<std::uint32_t> words;
  const char* reject = "";

  bool emit(const Decoder& d, const Analysis& a) {
    d_ = &d; a_ = &a; words.clear(); fixups_.clear(); exits_.clear(); reject = "";
    labels_.assign(d.count, kUnbound);
    allocate();
    prologue();
    for (unsigned k = 0; k < d.count; ++k) {
      labels_[k] = here();
      if (a.leader[k]) {
        unsigned steps = 1;
        while (k + steps < d.count && !a.leader[k + steps]) ++steps;
        block_begin_ = k; block_steps_ = steps;
        add_imm(kSteps, kSteps, steps, true);
      }
      if (!instruction(k)) return false;
    }
    const Ins& last = d.ins[d.count - 1];
    if (!last.terminator()) jump_exit(d.head + d.length, 0, Left, kAlways);
    finish();
    return true;
  }

 private:
  enum : unsigned { kState = 19, kSteps = 20, kFirstGuest = 21, kGuestRegs = 8, kAlways = 14, kUnbound = ~0u };
  enum : unsigned { T0 = 9, T1 = 10, T2 = 11, T3 = 12, T4 = 13, T5 = 14, kCall = 16, ZR = 31, SP = 31 };
  enum FixKind { FixB, FixCond, FixTbz, FixCbnz };
  struct Fixup { unsigned at; FixKind kind; unsigned label; bool exit; };
  struct ExitStub { std::uint64_t rip; unsigned adjust; std::uint64_t reason; unsigned position; };

  const Decoder* d_ = nullptr;
  const Analysis* a_ = nullptr;
  std::array<std::uint8_t, 16> map_{};
  std::array<bool, 16> used_{}, written_{};
  std::vector<unsigned> labels_;
  std::vector<Fixup> fixups_;
  std::vector<ExitStub> exits_;
  unsigned block_begin_ = 0, block_steps_ = 0, epilogue_ = kUnbound;
  unsigned segment_ = 0;                                  // segmento del último address()
  static constexpr std::uint64_t kDynamic = ~0ULL;        // salida con RIP ya escrito

  static constexpr unsigned off(std::size_t field) noexcept { return unsigned(field / 8); }
#define ORBITA_OFF(field) off(offsetof(State, field))

  unsigned here() const noexcept { return unsigned(words.size()); }
  void w(std::uint32_t word) { words.push_back(word); }

  // --- instrucciones ARM64 ---
  void mov(unsigned rd, unsigned rm, bool x = true) { if (rd != rm || !x) w((x ? 0xaa0003e0u : 0x2a0003e0u) | rm << 16 | rd); }
  void movimm(unsigned rd, std::uint64_t value) {
    bool first = true;
    for (unsigned k = 0; k < 4; ++k) {
      const std::uint32_t chunk = std::uint32_t(value >> (16 * k)) & 0xffffu;
      if (!chunk && !(first && k == 3)) continue;
      w((first ? 0xd2800000u : 0xf2800000u) | k << 21 | chunk << 5 | rd);
      first = false;
    }
  }
  void arith(std::uint32_t base, unsigned rd, unsigned rn, unsigned rm, bool x) {
    w((x ? base : base & 0x7fffffffu) | rm << 16 | rn << 5 | rd);
  }
  void add(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0x8b000000u, rd, rn, rm, x); }
  void adds(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xab000000u, rd, rn, rm, x); }
  void sub(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xcb000000u, rd, rn, rm, x); }
  void subs(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xeb000000u, rd, rn, rm, x); }
  void and_(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0x8a000000u, rd, rn, rm, x); }
  void ands(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xea000000u, rd, rn, rm, x); }
  void orr(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xaa000000u, rd, rn, rm, x); }
  void eor(unsigned rd, unsigned rn, unsigned rm, bool x = true) { arith(0xca000000u, rd, rn, rm, x); }
  void mvn(unsigned rd, unsigned rm, bool x = true) { w((x ? 0xaa2003e0u : 0x2a2003e0u) | rm << 16 | rd); }
  void add_shift(unsigned rd, unsigned rn, unsigned rm, unsigned shift) { w(0x8b000000u | rm << 16 | shift << 10 | rn << 5 | rd); }
  void add_imm(unsigned rd, unsigned rn, std::uint32_t imm, bool plus) {
    // imm < 2^24, en uno o dos trozos de 12 bits.
    const std::uint32_t base = plus ? 0x91000000u : 0xd1000000u;
    const std::uint32_t low = imm & 0xfffu, high = (imm >> 12) & 0xfffu;
    if (low || !high) w(base | low << 10 | rn << 5 | rd);
    if (high) w(base | 1u << 22 | high << 10 | ((low || !high) ? rd : rn) << 5 | rd);
  }
  void ubfm(unsigned rd, unsigned rn, unsigned immr, unsigned imms, bool x = true) {
    w((x ? 0xd3400000u : 0x53000000u) | immr << 16 | imms << 10 | rn << 5 | rd);
  }
  void sbfm(unsigned rd, unsigned rn, unsigned immr, unsigned imms, bool x = true) {
    w((x ? 0x93400000u : 0x13000000u) | immr << 16 | imms << 10 | rn << 5 | rd);
  }
  void lsl(unsigned rd, unsigned rn, unsigned s, bool x = true) { const unsigned n = x ? 64 : 32; ubfm(rd, rn, (n - s) % n, n - 1 - s, x); }
  void lsr(unsigned rd, unsigned rn, unsigned s, bool x = true) { ubfm(rd, rn, s, x ? 63 : 31, x); }
  void asr(unsigned rd, unsigned rn, unsigned s, bool x = true) { sbfm(rd, rn, s, x ? 63 : 31, x); }
  void bfxil8(unsigned rd, unsigned rn) { w(0xb3400000u | 7u << 10 | rn << 5 | rd); }
  void ldr(unsigned rt, unsigned rn, unsigned slot) { w(0xf9400000u | slot << 10 | rn << 5 | rt); }
  void str(unsigned rt, unsigned rn, unsigned slot) { w(0xf9000000u | slot << 10 | rn << 5 | rt); }
  void cset(unsigned rd, unsigned cond) { w(0x9a9f07e0u | (cond ^ 1u) << 12 | rd); }
  void mrs_nzcv(unsigned rt) { w(0xd53b4200u | rt); }
  void msr_nzcv(unsigned rt) { w(0xd51b4200u | rt); }

  void branch(FixKind kind, unsigned label, bool exit, std::uint32_t word) {
    fixups_.push_back({here(), kind, label, exit});
    w(word);
  }
  unsigned exit_label(std::uint64_t rip, unsigned adjust, std::uint64_t reason) {
    for (unsigned k = 0; k < exits_.size(); ++k)
      if (exits_[k].rip == rip && exits_[k].adjust == adjust && exits_[k].reason == reason) return k;
    exits_.push_back({rip, adjust, reason, kUnbound});
    return unsigned(exits_.size() - 1);
  }
  void jump_exit(std::uint64_t rip, unsigned adjust, std::uint64_t reason, unsigned cond) {
    const unsigned label = exit_label(rip, adjust, reason);
    if (cond == kAlways) branch(FixB, label, true, 0x14000000u);
    else branch(FixCond, label, true, 0x54000000u | cond);
  }

  // --- registros del invitado ---
  void allocate() {
    std::array<unsigned, 16> uses{};
    used_.fill(false); written_.fill(false); map_.fill(0xff);
    auto touch = [&](const Operand& o, bool write) {
      if (o.type == Operand::Reg) { ++uses[o.reg]; used_[o.reg] = true; if (write) written_[o.reg] = true; }
      if (o.type == Operand::Mem) {
        if (o.base < 16) { ++uses[o.base]; used_[o.base] = true; }
        if (o.index < 16) { ++uses[o.index]; used_[o.index] = true; }
      }
    };
    for (unsigned k = 0; k < d_->count; ++k) {
      const Ins& i = d_->ins[k];
      const bool writes = i.kind != Ins::Jcc && i.kind != Ins::Jmp && i.kind != Ins::Nop &&
          !(i.kind == Ins::Alu && (i.op == Ins::Cmp || i.op == Ins::Test));
      touch(i.dst, writes);
      touch(i.src, false);
      if (i.stack()) touch(Decoder::stack_pointer(), true);
      if (i.kind == Ins::Leave) { touch(Decoder::frame_pointer(), true); }
      if (i.kind == Ins::Cdq) { touch(Decoder::frame_pointer(0), false); touch(Decoder::frame_pointer(2), true); }
      if (i.kind == Ins::Xchg) touch(i.src, true);
    }
    for (unsigned slot = 0; slot < kGuestRegs; ++slot) {
      unsigned best = 16;
      for (unsigned r = 0; r < 16; ++r)
        if (used_[r] && map_[r] == 0xff && (best == 16 || uses[r] > uses[best])) best = r;
      if (best == 16) break;
      map_[best] = std::uint8_t(kFirstGuest + slot);
    }
  }
  unsigned source(unsigned guest, unsigned temp) {
    if (map_[guest] != 0xff) return map_[guest];
    ldr(temp, kState, guest);
    return temp;
  }
  void store(unsigned guest, unsigned value) {
    if (map_[guest] != 0xff) mov(map_[guest], value);
    else str(value, kState, guest);
  }
  // Inserta los `bits` bajos de value en el registro del invitado (o en su byte alto).
  void insert(unsigned guest, unsigned value, unsigned bits, bool high) {
    const std::uint32_t word = high ? (0xb3400000u | 56u << 16 | 7u << 10) : (0xb3400000u | (bits - 1) << 10);
    if (map_[guest] != 0xff) { w(word | value << 5 | map_[guest]); return; }
    ldr(T5, kState, guest);
    w(word | value << 5 | T5);
    str(T5, kState, guest);
  }
  void store_operand(const Operand& dst, unsigned value, unsigned width) {
    if (width == 8) store(dst.reg, value);
    else if (width == 4) { mov(value, value, false); store(dst.reg, value); }
    else insert(dst.reg, value, 8 * width, dst.high);
  }
  // Valor de un operando registro; el byte alto baja a los bits 0..7 de temp.
  unsigned value_of(const Operand& o, unsigned temp) {
    const unsigned r = source(o.reg, temp);
    if (!o.high) return r;
    lsr(temp, r, 8);
    return temp;
  }

  void prologue() {
    w(0xa9ba7bfdu);                       // stp x29,x30,[sp,#-96]!
    w(0xa90153f3u);                       // stp x19,x20,[sp,#16]
    w(0xa9025bf5u);                       // stp x21,x22,[sp,#32]
    w(0xa90363f7u);                       // stp x23,x24,[sp,#48]
    w(0xa9046bf9u);                       // stp x25,x26,[sp,#64]
    w(0xa90573fbu);                       // stp x27,x28,[sp,#80]
    mov(kState, 0);
    movimm(kSteps, 0);
    for (unsigned r = 0; r < 16; ++r) if (map_[r] != 0xff) ldr(map_[r], kState, r);
  }
  void finish() {
    for (auto& stub : exits_) {
      stub.position = here();
      if (stub.adjust) add_imm(kSteps, kSteps, stub.adjust, false);
      if (stub.rip != kDynamic) {
        movimm(T0, stub.rip);
        str(T0, kState, ORBITA_OFF(rip));
        movimm(T0, stub.reason);
        str(T0, kState, ORBITA_OFF(exit_reason));
      }
      branch(FixB, 0, false, 0x14000000u);
      fixups_.back().label = kUnbound;    // al epílogo
    }
    epilogue_ = here();
    for (unsigned r = 0; r < 16; ++r) if (map_[r] != 0xff && written_[r]) str(map_[r], kState, r);
    str(kSteps, kState, ORBITA_OFF(steps));
    movimm(T0, (a_->eager_cf ? 1u : 0u) | (a_->eager_of ? 2u : 0u));
    str(T0, kState, ORBITA_OFF(eager));
    w(0xa94153f3u);                       // ldp x19,x20,[sp,#16]
    w(0xa9425bf5u);                       // ldp x21,x22,[sp,#32]
    w(0xa94363f7u);                       // ldp x23,x24,[sp,#48]
    w(0xa9446bf9u);                       // ldp x25,x26,[sp,#64]
    w(0xa94573fbu);                       // ldp x27,x28,[sp,#80]
    w(0xa8c67bfdu);                       // ldp x29,x30,[sp],#96
    w(0xd65f03c0u);                       // ret
    for (const auto& f : fixups_) {
      const unsigned target = f.exit ? exits_[f.label].position : f.label == kUnbound ? epilogue_ : labels_[f.label];
      const std::int32_t delta = std::int32_t(target) - std::int32_t(f.at);
      std::uint32_t& word = words[f.at];
      switch (f.kind) {
        case FixB: word |= std::uint32_t(delta) & 0x03ffffffu; break;
        case FixCond: case FixCbnz: word |= (std::uint32_t(delta) & 0x7ffffu) << 5; break;
        case FixTbz: word |= (std::uint32_t(delta) & 0x3fffu) << 5; break;
      }
    }
  }

  // --- memoria ---
  void address(const Operand& m, unsigned rd) {
    segment_ = m.segment;
    if (m.absolute) { movimm(rd, std::uint64_t(m.disp)); return; }
    if (m.base < 16 && m.index < 16) {
      const unsigned index = source(m.index, T4);
      const unsigned base = source(m.base, rd);
      add_shift(rd, base, index, m.scale);
    } else if (m.base < 16) {
      mov(rd, source(m.base, rd));
    } else if (m.index < 16) {
      lsl(rd, source(m.index, T4), m.scale);
    } else {
      movimm(rd, 0);
    }
    if (!m.disp) return;
    const std::uint64_t magnitude = m.disp < 0 ? std::uint64_t(-m.disp) : std::uint64_t(m.disp);
    if (magnitude < (1u << 24)) add_imm(rd, rd, std::uint32_t(magnitude), m.disp > 0);
    else { movimm(T4, std::uint64_t(m.disp)); add(rd, rd, T4); }
  }
  void memory_exit(unsigned k) {
    const unsigned label = exit_label(d_->head + d_->ins[k].begin, block_begin_ + block_steps_ - k, Memory);
    branch(FixCbnz, label, true, 0x35000000u);          // cbnz w0, salida
  }
  // Dirección en T0. Deja el valor en T0.
  void read(unsigned k, unsigned bytes, bool keep_nzcv) {
    if (keep_nzcv) { mrs_nzcv(T1); str(T1, kState, ORBITA_OFF(scratch) + 3); }
    mov(1, T0);
    ldr(0, kState, ORBITA_OFF(context));
    movimm(2, bytes | segment_ << 8);
    segment_ = 0;
    add_imm(3, kState, unsigned(offsetof(State, scratch)), true);
    ldr(kCall, kState, ORBITA_OFF(read));
    w(0xd63f0000u | kCall << 5);
    memory_exit(k);
    if (keep_nzcv) { ldr(T1, kState, ORBITA_OFF(scratch) + 3); msr_nzcv(T1); }
    ldr(T0, kState, ORBITA_OFF(scratch));
  }
  // Dirección en x1 y valor en x3 ya colocados.
  void write(unsigned k, unsigned bytes, bool keep_nzcv) {
    if (keep_nzcv) { mrs_nzcv(T1); str(T1, kState, ORBITA_OFF(scratch) + 3); }
    ldr(0, kState, ORBITA_OFF(context));
    movimm(2, bytes | segment_ << 8);
    segment_ = 0;
    ldr(kCall, kState, ORBITA_OFF(write));
    w(0xd63f0000u | kCall << 5);
    memory_exit(k);
    if (keep_nzcv) { ldr(T1, kState, ORBITA_OFF(scratch) + 3); msr_nzcv(T1); }
  }

  // Condición x86 leída de las banderas de entrada (State::flags). Deja NZCV
  // listo y devuelve la condición ARM. Gasta T0, T1 y T2. NZCV no llevaba nada:
  // en este punto ninguna instrucción de la región ha escrito banderas.
  unsigned entry_test(unsigned x86) {
    enum : std::uint64_t { CF = 1, PF = 4, ZF = 64, SF = 128, OF = 2048 };
    ldr(T0, kState, ORBITA_OFF(flags));
    auto bits = [&](std::uint64_t mask) { movimm(T2, mask); ands(ZR, T0, T2); };
    switch (x86 >> 1) {
      case 0: bits(OF); break;
      case 1: bits(CF); break;
      case 2: bits(ZF); break;
      case 3: bits(CF | ZF); break;
      case 4: bits(SF); break;
      case 5: bits(PF); break;
      default:
        // SF != OF: OF baja cuatro bits y queda sobre SF.
        w(0xca400000u | T0 << 16 | 4u << 10 | T0 << 5 | T1);     // eor T1, T0, T0, lsr #4
        movimm(T2, SF); and_(T1, T1, T2);
        if ((x86 >> 1) == 7) { movimm(T2, ZF); and_(T0, T0, T2); orr(T1, T1, T0); }
        ands(ZR, T1, T1);
    }
    return (x86 & 1) ? 0u : 1u;     // cumple: NE; negada: EQ
  }
  unsigned condition(unsigned k) {
    const unsigned cond = arm_condition(d_->ins[k].cond, a_->classes[k]);
    return cond == kEntryCondition ? entry_test(d_->ins[k].cond) : cond;
  }
  // Salida con el RIP que está en `reg`, si es una dirección canónica; si no,
  // el intérprete repite la instrucción y da el fallo exacto. Va antes de tocar
  // cualquier estado del invitado.
  void canonical_or_exit(unsigned k, unsigned reg) {
    sbfm(T2, reg, 0, 47);
    eor(T2, T2, reg);
    const unsigned label = exit_label(d_->head + d_->ins[k].begin, block_begin_ + block_steps_ - k, Memory);
    branch(FixCbnz, label, true, 0xb5000000u | T2);
  }
  void dynamic_exit(unsigned reg) {
    str(reg, kState, ORBITA_OFF(rip));
    movimm(T1, Left);
    str(T1, kState, ORBITA_OFF(exit_reason));
    branch(FixB, exit_label(kDynamic, 0, Left), true, 0x14000000u);
  }

  // --- banderas ---
  // Operación que deja NZCV como x86 para el ancho dado. Resultado en rd.
  void flag_op(const Ins& i, unsigned rd, unsigned lhs, unsigned rhs) {
    const bool narrow = i.width < 4;
    const unsigned lift = 64 - 8 * i.width;
    unsigned a = lhs, b = rhs;
    if (narrow) { lsl(T3, lhs, lift); lsl(T4, rhs, lift); a = T3; b = T4; }
    const bool wide = i.width == 8 || narrow;
    Ins::Op op = i.op;
    if (i.kind == Ins::Inc) op = Ins::Add;
    if (i.kind == Ins::Dec) op = Ins::Sub;
    switch (op) {
      case Ins::Add: adds(rd, a, b, wide); break;
      case Ins::Sub: case Ins::Cmp: subs(rd, a, b, wide); break;
      case Ins::And: case Ins::Test: ands(rd, a, b, wide); break;
      case Ins::Or: orr(rd, a, b, wide); ands(ZR, rd, rd, wide); break;
      case Ins::Xor: eor(rd, a, b, wide); ands(ZR, rd, rd, wide); break;
      default: break;
    }
    if (narrow) lsr(rd, rd, lift);
  }
  void record(unsigned k, unsigned lhs, unsigned rhs, unsigned result, bool before) {
    const Ins& i = d_->ins[k];
    const bool arithmetic = Analysis::arithmetic(i);
    if (before) {
      if (!a_->record[k] || !arithmetic) return;
      str(lhs, kState, ORBITA_OFF(arith_lhs));
      str(rhs, kState, ORBITA_OFF(arith_rhs));
      return;
    }
    // NZCV sigue siendo el de esta operación: de ahí salen CF y OF al día.
    const std::uint8_t cls = flag_class(i);
    if (a_->eager_cf) {
      if (cls == kSub) { cset(T5, 3); str(T5, kState, ORBITA_OFF(carry)); }
      else if (cls == kAdd) { cset(T5, 2); str(T5, kState, ORBITA_OFF(carry)); }
      else if (cls == kLogic) str(ZR, kState, ORBITA_OFF(carry));
    }
    if (a_->eager_of) {
      if (cls == kSub || cls == kAdd || cls == kIncDec) { cset(T5, 6); str(T5, kState, ORBITA_OFF(overflow)); }
      else if (cls == kLogic) str(ZR, kState, ORBITA_OFF(overflow));
    }
    if (!a_->record[k]) return;
    Flag kind = Flag::Logic;
    switch (i.kind) {
      case Ins::Inc: kind = Flag::Inc; break;
      case Ins::Dec: kind = Flag::Dec; break;
      case Ins::Neg: kind = Flag::Sub; break;
      case Ins::Shift: kind = i.op == Ins::Shl ? Flag::Shl : i.op == Ins::Shr ? Flag::Shr : Flag::Sar; break;
      default:
        kind = i.op == Ins::Add ? Flag::Add : (i.op == Ins::Sub || i.op == Ins::Cmp) ? Flag::Sub : Flag::Logic;
    }
    movimm(T5, std::uint64_t(kind) | std::uint64_t(i.width) << 8);
    if (arithmetic) {
      str(result, kState, ORBITA_OFF(arith_result));
      str(T5, kState, ORBITA_OFF(arith_kind));
    } else str(result, kState, ORBITA_OFF(flag_result));
    str(T5, kState, ORBITA_OFF(flag_kind));
  }

  bool instruction(unsigned k) {
    const Ins& i = d_->ins[k];
    const bool x = i.width == 8;
    switch (i.kind) {
      case Ins::Nop: return true;
      case Ins::Mov:
        if (i.dst.type == Operand::Reg) {
          if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, i.width, true); }
          else if (i.src.type == Operand::Imm) movimm(T0, i.width == 4 ? std::uint32_t(i.src.imm) : i.src.imm);
          else mov(T0, value_of(i.src, T0));
          store_operand(i.dst, T0, i.width);
        } else {
          address(i.dst, 1);
          if (i.src.type == Operand::Imm) movimm(3, i.src.imm);
          else mov(3, value_of(i.src, 3));
          write(k, i.width, true);
        }
        return true;
      case Ins::Movzx: case Ins::Movsx: {
        if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, i.source_width, true); }
        else mov(T0, value_of(i.src, T0));
        const unsigned top = 8 * i.source_width - 1;
        if (i.kind == Ins::Movzx) ubfm(T0, T0, 0, top, false);
        else sbfm(T0, T0, 0, top, x);
        store(i.dst.reg, T0);
        return true;
      }
      case Ins::Lea:
        address(i.src, T0);
        if (!x) mov(T0, T0, false);
        store(i.dst.reg, T0);
        return true;
      case Ins::Not:
        mvn(T0, value_of(i.dst, T1), x);
        store_operand(i.dst, T0, i.width);
        return true;
      case Ins::Neg: {
        const unsigned value = value_of(i.dst, T1);
        if (a_->record[k]) { str(ZR, kState, ORBITA_OFF(arith_lhs)); str(value, kState, ORBITA_OFF(arith_rhs)); }
        if (i.width < 4) {
          const unsigned lift = 64 - 8 * i.width;
          lsl(T4, value, lift); subs(T0, ZR, T4); lsr(T0, T0, lift);
        } else subs(T0, ZR, value, x);
        store_operand(i.dst, T0, i.width);
        record(k, 0, 0, T0, false);
        return true;
      }
      case Ins::Shift: {
        const unsigned value = value_of(i.dst, T1);
        const unsigned count = unsigned(i.src.imm), bits = 8 * i.width;
        if (a_->record[k]) {
          str(value, kState, ORBITA_OFF(flag_lhs));
          movimm(T2, count); str(T2, kState, ORBITA_OFF(flag_rhs));
        }
        if (a_->eager_cf) {
          const unsigned bit = i.op == Ins::Shl ? bits - count : count - 1;
          ubfm(T5, value, bit, bit);
          str(T5, kState, ORBITA_OFF(carry));
        }
        // OF de un desplazamiento de un bit, a la derecha: el signo original (SHR) o cero (SAR).
        if (a_->eager_of && count == 1 && i.op != Ins::Shl) {
          if (i.op == Ins::Shr) { ubfm(T5, value, bits - 1, bits - 1); str(T5, kState, ORBITA_OFF(overflow)); }
          else str(ZR, kState, ORBITA_OFF(overflow));
        }
        if (i.width >= 4) {
          if (i.op == Ins::Shl) lsl(T0, value, count, x);
          else if (i.op == Ins::Shr) lsr(T0, value, count, x);
          else asr(T0, value, count, x);
          ands(ZR, T0, T0, x);
        } else {
          // Ancho corto: el resultado se sube a los bits altos para que N y Z sean los suyos.
          const unsigned lift = 64 - bits;
          if (i.op == Ins::Shl) { lsl(T3, value, lift + count); lsr(T0, T3, lift); }
          else if (i.op == Ins::Shr) { ubfm(T0, value, 0, bits - 1); lsr(T0, T0, count); lsl(T3, T0, lift); }
          else { sbfm(T0, value, 0, bits - 1); asr(T0, T0, count); lsl(T3, T0, lift); }
          ands(ZR, T3, T3);
        }
        // SHL de un bit: OF = signo del resultado distinto del signo original.
        if (a_->eager_of && count == 1 && i.op == Ins::Shl) {
          eor(T5, T0, value);
          ubfm(T5, T5, bits - 1, bits - 1);
          str(T5, kState, ORBITA_OFF(overflow));
        }
        store_operand(i.dst, T0, i.width);
        record(k, 0, 0, T0, false);
        return true;
      }
      case Ins::Cmov: {
        // La lectura de memoria ocurre aunque la condición no se cumpla, y un
        // destino de 32 bits siempre queda extendido con ceros.
        unsigned value = T3;
        if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, i.width, true); mov(T3, T0); }
        else value = source(i.src.reg, T3);
        const unsigned cond = condition(k);
        const unsigned old = source(i.dst.reg, T1);
        w((x ? 0x9a800000u : 0x1a800000u) | old << 16 | cond << 12 | value << 5 | T0);   // csel
        store(i.dst.reg, T0);
        return true;
      }
      case Ins::Setcc: {
        if (i.dst.type == Operand::Reg) { cset(T0, condition(k)); store_operand(i.dst, T0, 1); return true; }
        address(i.dst, 1);
        cset(3, condition(k));
        write(k, 1, true);
        return true;
      }
      case Ins::Mul: {
        unsigned lhs = T1, rhs = T2;
        if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, i.width, false); mov(i.three ? T1 : T2, T0); }
        else if (i.three) lhs = source(i.src.reg, T1);
        else rhs = source(i.src.reg, T2);
        if (i.three) movimm(T2, i.imm3);
        else lhs = source(i.dst.reg, T1);
        w((x ? 0x9b007c00u : 0x1b007c00u) | rhs << 16 | lhs << 5 | T0);   // mul
        // CF = OF = el producto con signo no cabe. IMUL no toca nada más.
        if (x) { w(0x9b407c00u | rhs << 16 | lhs << 5 | T5); asr(T3, T0, 63); }       // smulh
        else { w(0x9b207c00u | rhs << 16 | lhs << 5 | T5); sbfm(T3, T0, 0, 31); }      // smull, sxtw
        subs(ZR, T5, T3);
        cset(T5, 1);
        str(T5, kState, ORBITA_OFF(carry));
        str(T5, kState, ORBITA_OFF(overflow));
        store(i.dst.reg, T0);
        return true;
      }
      case Ins::Alu: case Ins::Inc: case Ins::Dec: {
        const bool compare = i.kind == Ins::Alu && (i.op == Ins::Cmp || i.op == Ins::Test);
        if (i.dst.type == Operand::Reg) {
          unsigned rhs = T2;
          if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, i.width, false); mov(T2, T0); }
          else if (i.src.type == Operand::Imm) movimm(T2, i.src.imm);
          else rhs = value_of(i.src, T2);
          const unsigned lhs = value_of(i.dst, T1);
          record(k, lhs, rhs, 0, true);
          flag_op(i, T0, lhs, rhs);
          if (!compare) store_operand(i.dst, T0, i.width);
          record(k, 0, 0, T0, false);
          return true;
        }
        // Destino en memoria: leer, calcular, escribir y solo entonces tocar banderas.
        address(i.dst, T0);
        str(T0, kState, ORBITA_OFF(scratch) + 1);
        read(k, i.width, false);
        auto right = [&]() -> unsigned {
          if (i.src.type == Operand::Imm) { movimm(T2, i.src.imm); return T2; }
          return value_of(i.src, T2);
        };
        if (!compare) {
          const unsigned rhs = right();
          Ins::Op op = i.kind == Ins::Inc ? Ins::Add : i.kind == Ins::Dec ? Ins::Sub : i.op;
          switch (op) {
            case Ins::Add: add(3, T0, rhs); break;
            case Ins::Sub: sub(3, T0, rhs); break;
            case Ins::And: and_(3, T0, rhs); break;
            case Ins::Or: orr(3, T0, rhs); break;
            default: eor(3, T0, rhs); break;
          }
          ldr(1, kState, ORBITA_OFF(scratch) + 1);
          segment_ = i.dst.segment;
          write(k, i.width, false);
          ldr(T0, kState, ORBITA_OFF(scratch));
        }
        mov(T1, T0);
        const unsigned rhs = right();
        record(k, T1, rhs, 0, true);
        flag_op(i, T0, T1, rhs);
        record(k, 0, 0, T0, false);
        return true;
      }
      case Ins::Jcc: case Ins::Jmp: {
        const bool conditional = i.kind == Ins::Jcc;
        const unsigned cond = conditional ? condition(k) : kAlways;
        const unsigned target = d_->index_of(i.target);
        if (target == d_->count) { jump_exit(i.target, 0, Left, cond); return true; }
        if (target > k) {
          if (conditional) branch(FixCond, target, false, 0x54000000u | cond);
          else branch(FixB, target, false, 0x14000000u);
          return true;
        }
        // Arista hacia atrás: aquí se mira el presupuesto, sin tocar NZCV.
        unsigned skip = kUnbound;
        if (conditional) { skip = here(); w(0x54000000u | (cond ^ 1u)); }
        ldr(T0, kState, ORBITA_OFF(limit));
        sub(T0, kSteps, T0);
        branch(FixTbz, exit_label(i.target, 0, Budget), true, 0xb6f80000u | T0);
        branch(FixB, target, false, 0x14000000u);
        if (skip != kUnbound) words[skip] |= (std::uint32_t(here() - skip) & 0x7ffffu) << 5;
        return true;
      }
      case Ins::Push: {
        // Primero se escribe; RSP solo baja si la memoria aceptó.
        if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, 8, true); mov(3, T0); }
        else if (i.src.type == Operand::Imm) movimm(3, i.src.imm);
        else mov(3, source(i.src.reg, 3));
        add_imm(1, source(4, T1), 8, false);
        str(1, kState, ORBITA_OFF(scratch) + 1);
        segment_ = 3;
        write(k, 8, true);
        ldr(T0, kState, ORBITA_OFF(scratch) + 1);
        store(4, T0);
        return true;
      }
      case Ins::Pop: case Ins::Ret: {
        mov(T0, source(4, T0));
        str(T0, kState, ORBITA_OFF(scratch) + 1);
        segment_ = 3;
        read(k, 8, true);
        if (i.kind == Ins::Ret) canonical_or_exit(k, T0);
        ldr(T1, kState, ORBITA_OFF(scratch) + 1);
        add_imm(T1, T1, 8 + unsigned(i.imm3), true);
        store(4, T1);
        if (i.kind == Ins::Pop) store(i.dst.reg, T0);
        else dynamic_exit(T0);
        return true;
      }
      case Ins::JmpInd: {
        if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, 8, true); }
        else mov(T0, source(i.src.reg, T0));
        canonical_or_exit(k, T0);
        dynamic_exit(T0);
        return true;
      }
      case Ins::Call: case Ins::CallInd: {
        // Destino comprobado, luego el retorno a la pila, y solo entonces RSP y RIP.
        if (i.kind == Ins::CallInd) {
          if (i.src.type == Operand::Mem) { address(i.src, T0); read(k, 8, true); }
          else mov(T0, source(i.src.reg, T0));
          canonical_or_exit(k, T0);
        } else movimm(T0, i.target);
        str(T0, kState, ORBITA_OFF(rip_next));
        movimm(3, d_->head + i.end);
        add_imm(1, source(4, T1), 8, false);
        str(1, kState, ORBITA_OFF(scratch) + 1);
        segment_ = 3;
        write(k, 8, true);
        ldr(T0, kState, ORBITA_OFF(scratch) + 1);
        store(4, T0);
        movimm(T0, d_->head + i.end); str(T0, kState, ORBITA_OFF(scratch) + 1);
        movimm(T0, d_->head + i.begin); str(T0, kState, ORBITA_OFF(scratch) + 2);
        ldr(T0, kState, ORBITA_OFF(rip_next));
        str(T0, kState, ORBITA_OFF(rip));
        movimm(T1, i.kind == Ins::Call ? Called : CalledIndirect);
        str(T1, kState, ORBITA_OFF(exit_reason));
        branch(FixB, exit_label(kDynamic, 0, Left), true, 0x14000000u);
        return true;
      }
      case Ins::Leave: {
        // RSP = RBP; POP RBP. Nada cambia si la lectura falla.
        mov(T0, source(5, T0));
        str(T0, kState, ORBITA_OFF(scratch) + 1);
        segment_ = 3;
        read(k, 8, true);
        ldr(T1, kState, ORBITA_OFF(scratch) + 1);
        add_imm(T1, T1, 8, true);
        store(4, T1);
        store(5, T0);
        return true;
      }
      case Ins::Cdq: {
        const unsigned value = source(0, T1);
        if (x) asr(T0, value, 63); else { asr(T0, value, 31, false); }
        store(2, T0);
        return true;
      }
      case Ins::Xchg: {
        if (i.width < 4) {
          // 16 bits: cada mitad baja cambia de dueño; lo de arriba se queda.
          mov(T0, source(i.dst.reg, T0)); mov(T1, source(i.src.reg, T1));
          insert(i.dst.reg, T1, 16, false); insert(i.src.reg, T0, 16, false);
          return true;
        }
        mov(T0, source(i.dst.reg, T0), x); mov(T1, source(i.src.reg, T1), x);
        if (!x) { mov(T0, T0, false); mov(T1, T1, false); }
        store(i.dst.reg, T1); store(i.src.reg, T0);
        return true;
      }
    }
    reject = "instrucción sin emisor";
    return false;
  }
#undef ORBITA_OFF
};

// ---------------------------------------------------------------------------
// Banderas x86 a partir del registro que deja la órbita. `before` son las
// banderas con las que se entró. Los bits que x86 deja indefinidos (AF en las
// lógicas y desplazamientos, OF en desplazamientos de más de 1) quedan en cero
// aquí; al integrarlo, el procesador virtual usa sus propias funciones.
inline std::uint64_t materialize_flags(const State& s, std::uint64_t before) noexcept {
  enum : std::uint64_t { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, OF = 2048 };
  std::uint64_t f = before;
  auto szp = [&](std::uint64_t r, unsigned bits) {
    const std::uint64_t mask = bits == 64 ? ~0ULL : ((1ULL << bits) - 1);
    r &= mask;
    f &= ~(PF | ZF | SF);
    if (!r) f |= ZF;
    if (r >> (bits - 1)) f |= SF;
    if (!(__builtin_popcountll(r & 0xff) & 1)) f |= PF;
  };
  auto set = [&](std::uint64_t flag, bool on) { f = on ? f | flag : f & ~flag; };
  if (const auto kind = Flag(s.arith_kind & 0xff); kind != Flag::None) {
    const unsigned bits = (unsigned(s.arith_kind >> 8) & 0xff) * 8;
    const std::uint64_t mask = bits == 64 ? ~0ULL : ((1ULL << bits) - 1), sign = 1ULL << (bits - 1);
    const std::uint64_t a = s.arith_lhs & mask, b = s.arith_rhs & mask, r = s.arith_result & mask;
    const bool subtract = kind == Flag::Sub || kind == Flag::Dec;
    szp(r, bits);
    set(AF, (a ^ b ^ r) & 16);
    set(OF, ((subtract ? (a ^ b) : ~(a ^ b)) & (a ^ r) & sign) != 0);
    if (kind == Flag::Add) set(CF, r < a);
    if (kind == Flag::Sub) set(CF, a < b);
  }
  const auto last = Flag(s.flag_kind & 0xff);
  if (last == Flag::Logic || last == Flag::Shl || last == Flag::Shr || last == Flag::Sar) {
    const unsigned bits = (unsigned(s.flag_kind >> 8) & 0xff) * 8;
    const std::uint64_t mask = bits == 64 ? ~0ULL : ((1ULL << bits) - 1), sign = 1ULL << (bits - 1);
    const std::uint64_t r = s.flag_result & mask;
    szp(r, bits);
    if (last == Flag::Logic) { set(CF, false); set(OF, false); }
    else {
      const std::uint64_t a = s.flag_lhs & mask, count = s.flag_rhs;
      const bool left = last == Flag::Shl;
      set(CF, (a >> (left ? bits - count : count - 1)) & 1);
      if (count == 1) set(OF, left ? ((r & sign) != 0) != ((f & CF) != 0) : last == Flag::Shr && (a & sign));
    }
  }
  if (s.eager & 1) set(CF, s.carry & 1);
  if (s.eager & 2) set(OF, s.overflow & 1);
  return f;
}

// ---------------------------------------------------------------------------
// Una región compilada.
class Region {
 public:
  Decoder decoder;
  Analysis analysis;
  const char* reject = "";
  std::vector<std::uint32_t> words;

  bool standalone = true;     // con su propia memoria ejecutable; si no, quien llama instala `words`

  bool compile(const std::uint8_t* code, unsigned bytes, std::uint64_t head) {
    release();
    if (!decoder.decode(code, bytes, head)) { reject = decoder.reject; return false; }
    if (!analysis.run(decoder)) { reject = analysis.reject; return false; }
    return build();
  }
  // Trayectoria desde head con hasta `bytes` disponibles. Devuelve cuántos bytes
  // del invitado cubre en decoder.length.
  bool compile_trace(const std::uint8_t* code, unsigned bytes, std::uint64_t head, unsigned minimum = 1) {
    release();
    if (!decoder.decode_trace(code, bytes, head)) { reject = decoder.reject; return false; }
    // Una condición que no se puede resolver corta la trayectoria justo antes.
    while (!analysis.run(decoder)) {
      if (!analysis.bad) { reject = analysis.reject; return false; }
      decoder.truncate(analysis.bad);
    }
    if (decoder.count < minimum) { reject = "trayectoria corta"; return false; }
    return build();
  }

 private:
  bool build() {
    Emitter emitter;
    if (!emitter.emit(decoder, analysis)) { reject = emitter.reject; return false; }
    words = std::move(emitter.words);
    if (!standalone) return true;
#ifdef COSMIC_ORBITA_NATIVE
    size_ = (words.size() * 4 + 4095) & ~std::size_t(4095);
    void* memory = mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) { reject = "sin memoria ejecutable"; size_ = 0; return false; }
    std::memcpy(memory, words.data(), words.size() * 4);
    if (mprotect(memory, size_, PROT_READ | PROT_EXEC) != 0) { munmap(memory, size_); size_ = 0; reject = "mprotect"; return false; }
    __builtin___clear_cache(static_cast<char*>(memory), static_cast<char*>(memory) + words.size() * 4);
    entry_ = reinterpret_cast<void (*)(State*)>(memory);
#endif
    return true;
  }

 public:
  bool native() const noexcept { return entry_ != nullptr; }
  void (*entry() const noexcept)(State*) { return entry_; }
  static void prepare(State& state) noexcept {
    state.steps = 0; state.flag_kind = 0; state.arith_kind = 0; state.eager = 0; state.exit_reason = Budget;
  }
  // Gira hasta salir. Entra con state.rip en la cabeza.
  void run(State& state) const noexcept {
    prepare(state);
    entry_(&state);
  }
  // Lo más que una vuelta puede pasarse del límite.
  unsigned overshoot() const noexcept { return decoder.count; }
  ~Region() { release(); }
  Region() = default;
  Region(const Region&) = delete;
  Region& operator=(const Region&) = delete;

 private:
  void (*entry_)(State*) = nullptr;
  std::size_t size_ = 0;
  void release() noexcept {
#ifdef COSMIC_ORBITA_NATIVE
    if (entry_) munmap(reinterpret_cast<void*>(entry_), size_);
#endif
    entry_ = nullptr; size_ = 0;
  }
};

// ---------------------------------------------------------------------------
// Almacén de código nativo de un procesador virtual. Dos vistas de la misma
// memoria: una para escribir y otra para ejecutar, así ninguna página es a la
// vez escribible y ejecutable. Cuando se llena se vacía entero.
class Arena {
 public:
  using Entry = void (*)(State*);
  ~Arena() { close(); }
  Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;

  bool open(std::size_t capacity) noexcept {
#ifdef COSMIC_ORBITA_NATIVE
    close();
    const int fd = int(syscall(SYS_memfd_create, "orbita", 1u /* MFD_CLOEXEC */));
    if (fd >= 0) {
      if (ftruncate(fd, off_t(capacity)) == 0) {
        void* write = mmap(nullptr, capacity, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        void* exec = mmap(nullptr, capacity, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
        if (write != MAP_FAILED && exec != MAP_FAILED) {
          write_ = static_cast<std::uint8_t*>(write); exec_ = static_cast<std::uint8_t*>(exec);
        } else {
          if (write != MAP_FAILED) munmap(write, capacity);
          if (exec != MAP_FAILED) munmap(exec, capacity);
        }
      }
      ::close(fd);
    }
    if (!write_) return false;
    capacity_ = capacity; used_ = 0;
    return true;
#else
    (void)capacity;
    return false;
#endif
  }
  bool ready() const noexcept { return write_ != nullptr; }
  std::size_t used() const noexcept { return used_; }
  // Copia el circuito y devuelve por dónde se entra; nullptr si no cabe.
  Entry install(const std::vector<std::uint32_t>& words) noexcept {
    const std::size_t bytes = words.size() * 4;
    if (!write_ || used_ + bytes > capacity_) return nullptr;
    std::memcpy(write_ + used_, words.data(), bytes);
    char* begin = reinterpret_cast<char*>(exec_ + used_);
    __builtin___clear_cache(begin, begin + bytes);
    used_ += bytes;
    return reinterpret_cast<Entry>(begin);
  }
  void reset() noexcept { used_ = 0; }

 private:
  std::uint8_t* write_ = nullptr;
  std::uint8_t* exec_ = nullptr;
  std::size_t capacity_ = 0, used_ = 0;
  void close() noexcept {
#ifdef COSMIC_ORBITA_NATIVE
    if (write_) { munmap(write_, capacity_); munmap(exec_, capacity_); }
#endif
    write_ = exec_ = nullptr; capacity_ = used_ = 0;
  }
};

}  // namespace cosmic_pc::orbita
