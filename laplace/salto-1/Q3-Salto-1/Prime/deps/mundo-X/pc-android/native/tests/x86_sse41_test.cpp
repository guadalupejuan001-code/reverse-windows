// SSE4.1 in long mode against the host processor: every form runs in the guest
// with random registers and memory, and the same instruction runs natively
// through an intrinsic. Register forms use xmm1 <- xmm2 (xmm0 is the implicit
// blend mask); memory forms read RIP-relative, so the immediate must be fetched
// before the operand is resolved.
#include "../long_mode_guest.hpp"
#include "../x86_cpu.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if defined(__x86_64__) && defined(__SSE4_1__)
#include <smmintrin.h>
#define NATIVE_SSE41 1
#else
#define NATIVE_SSE41 0
#endif

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::StepResult;
using Vector = std::array<std::uint8_t, 16>;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint64_t code_address = 0xa000, data_address = 0xc200;
constexpr std::uint32_t arithmetic = Cpu::CF | Cpu::PF | Cpu::AF | Cpu::ZF | Cpu::SF | Cpu::OF;
unsigned checks = 0, native = 0;
std::mt19937_64 rng(0x5e41);

void check(bool ok, const std::string& message) {
  ++checks;
  if (!ok) throw std::runtime_error(message);
}

void set_long_mode(Cpu& cpu) {
  cpu.reset();
  cpu.use_windows_x64_profile();
  const auto disk = cosmic_pc::long_mode_boot_disk();
  cpu.memory.write_block(0x7c00, disk.data(), disk.size());
  cpu.interrupt_hook = [](Cpu& guest, std::uint8_t vector) {
    if (vector != 0x15 || guest.reg16(Cpu::EAX) != 0x2401) guest.fail("Unexpected BIOS interrupt");
    guest.a20_enabled = true;
    guest.set_reg8(4, 0);
    guest.set_flag(Cpu::CF, false);
    return true;
  };
  for (unsigned i = 0; i < 10000; ++i) {
    if (std::string_view(cpu.mode_name()) == "long64") { cpu.cr4 |= 0x200; return; }
    if (cpu.step() == StepResult::Faulted) throw std::runtime_error(cpu.fault->describe());
  }
  throw std::runtime_error("SSE4.1 fixture did not enter long mode");
}

Vector random_vector() {
  Vector v{};
  for (auto& b : v) b = std::uint8_t(rng());
  // Some lanes repeat or are extreme, so min/max/compare see ties and limits.
  if (rng() % 4 == 0) for (unsigned i = 0; i < 16; i += 4) v[i + 1] = v[i];
  if (rng() % 5 == 0) v[rng() % 16] = 0x80;
  return v;
}

// 66 [REX] 0F map op modrm [disp32] [imm8]
Bytes code(unsigned map, unsigned op, int imm, bool memory, unsigned rex = 0, unsigned reg = 1, unsigned rm = 2) {
  Bytes b{0x66};
  if (rex) b.push_back(std::uint8_t(rex));
  b.insert(b.end(), {0x0f, std::uint8_t(map), std::uint8_t(op)});
  if (memory) {
    b.push_back(std::uint8_t(0x05 | (reg << 3)));
    const auto end = code_address + b.size() + 4 + (imm >= 0 ? 1 : 0);
    const auto displacement = std::uint32_t(data_address - end);
    for (unsigned i = 0; i < 4; ++i) b.push_back(std::uint8_t(displacement >> (8 * i)));
  } else {
    b.push_back(std::uint8_t(0xc0 | (reg << 3) | rm));
  }
  if (imm >= 0) b.push_back(std::uint8_t(imm));
  return b;
}

void retire(Cpu& cpu, const Bytes& bytes, const std::string& what) {
  cpu.eip = code_address;
  cpu.halted = false;
  cpu.fault.reset();
  cpu.memory.write_block(code_address, bytes.data(), bytes.size());
  const auto before = cpu.instructions;
  if (cpu.step() == StepResult::Faulted) throw std::runtime_error(what + ": " + cpu.fault->describe());
  check(cpu.eip == code_address + bytes.size() && cpu.instructions == before + 1, what + " did not retire once");
}

#if NATIVE_SSE41
Vector from(__m128i v) { Vector r; std::memcpy(r.data(), &v, 16); return r; }
Vector from(__m128 v) { Vector r; std::memcpy(r.data(), &v, 16); return r; }
Vector from(__m128d v) { Vector r; std::memcpy(r.data(), &v, 16); return r; }
__m128i i(const Vector& v) { __m128i r; std::memcpy(&r, v.data(), 16); return r; }
__m128 f(const Vector& v) { __m128 r; std::memcpy(&r, v.data(), 16); return r; }
__m128d d(const Vector& v) { __m128d r; std::memcpy(&r, v.data(), 16); return r; }

struct Case {
  unsigned map, op;
  int imm;
  Vector (*oracle)(const Vector& dst, const Vector& src, const Vector& mask);
  const char* name;
  bool memory = true;
};

#define I2(name, expr) [](const Vector& a, const Vector& b, const Vector&) { return from(expr(i(a), i(b))); }
#define F2(name, expr) [](const Vector& a, const Vector& b, const Vector&) { return from(expr(f(a), f(b))); }
#define D2(name, expr) [](const Vector& a, const Vector& b, const Vector&) { return from(expr(d(a), d(b))); }
#define I1(expr) [](const Vector&, const Vector& b, const Vector&) { return from(expr(i(b))); }

template <int imm> Vector blendps(const Vector& a, const Vector& b, const Vector&) { return from(_mm_blend_ps(f(a), f(b), imm)); }
template <int imm> Vector blendpd(const Vector& a, const Vector& b, const Vector&) { return from(_mm_blend_pd(d(a), d(b), imm)); }
template <int imm> Vector pblendw(const Vector& a, const Vector& b, const Vector&) { return from(_mm_blend_epi16(i(a), i(b), imm)); }
template <int imm> Vector mpsadbw(const Vector& a, const Vector& b, const Vector&) { return from(_mm_mpsadbw_epu8(i(a), i(b), imm)); }
template <int imm> Vector insertps(const Vector& a, const Vector& b, const Vector&) { return from(_mm_insert_ps(f(a), f(b), imm)); }

std::vector<Case> integer_cases() {
  return {
      {0x38, 0x10, -1, [](const Vector& a, const Vector& b, const Vector& m) { return from(_mm_blendv_epi8(i(a), i(b), i(m))); }, "PBLENDVB"},
      {0x38, 0x14, -1, [](const Vector& a, const Vector& b, const Vector& m) { return from(_mm_blendv_ps(f(a), f(b), f(m))); }, "BLENDVPS"},
      {0x38, 0x15, -1, [](const Vector& a, const Vector& b, const Vector& m) { return from(_mm_blendv_pd(d(a), d(b), d(m))); }, "BLENDVPD"},
      {0x38, 0x20, -1, I1(_mm_cvtepi8_epi16), "PMOVSXBW"}, {0x38, 0x21, -1, I1(_mm_cvtepi8_epi32), "PMOVSXBD"},
      {0x38, 0x22, -1, I1(_mm_cvtepi8_epi64), "PMOVSXBQ"}, {0x38, 0x23, -1, I1(_mm_cvtepi16_epi32), "PMOVSXWD"},
      {0x38, 0x24, -1, I1(_mm_cvtepi16_epi64), "PMOVSXWQ"}, {0x38, 0x25, -1, I1(_mm_cvtepi32_epi64), "PMOVSXDQ"},
      {0x38, 0x30, -1, I1(_mm_cvtepu8_epi16), "PMOVZXBW"}, {0x38, 0x31, -1, I1(_mm_cvtepu8_epi32), "PMOVZXBD"},
      {0x38, 0x32, -1, I1(_mm_cvtepu8_epi64), "PMOVZXBQ"}, {0x38, 0x33, -1, I1(_mm_cvtepu16_epi32), "PMOVZXWD"},
      {0x38, 0x34, -1, I1(_mm_cvtepu16_epi64), "PMOVZXWQ"}, {0x38, 0x35, -1, I1(_mm_cvtepu32_epi64), "PMOVZXDQ"},
      {0x38, 0x28, -1, I2(x, _mm_mul_epi32), "PMULDQ"}, {0x38, 0x29, -1, I2(x, _mm_cmpeq_epi64), "PCMPEQQ"},
      {0x38, 0x2b, -1, I2(x, _mm_packus_epi32), "PACKUSDW"},
      {0x38, 0x38, -1, I2(x, _mm_min_epi8), "PMINSB"}, {0x38, 0x39, -1, I2(x, _mm_min_epi32), "PMINSD"},
      {0x38, 0x3a, -1, I2(x, _mm_min_epu16), "PMINUW"}, {0x38, 0x3b, -1, I2(x, _mm_min_epu32), "PMINUD"},
      {0x38, 0x3c, -1, I2(x, _mm_max_epi8), "PMAXSB"}, {0x38, 0x3d, -1, I2(x, _mm_max_epi32), "PMAXSD"},
      {0x38, 0x3e, -1, I2(x, _mm_max_epu16), "PMAXUW"}, {0x38, 0x3f, -1, I2(x, _mm_max_epu32), "PMAXUD"},
      {0x38, 0x40, -1, I2(x, _mm_mullo_epi32), "PMULLD"},
      {0x38, 0x41, -1, I1(_mm_minpos_epu16), "PHMINPOSUW"},
      {0x3a, 0x0c, 0x05, blendps<0x05>, "BLENDPS 05"}, {0x3a, 0x0c, 0x0e, blendps<0x0e>, "BLENDPS 0e"},
      {0x3a, 0x0d, 0x02, blendpd<0x02>, "BLENDPD 02"}, {0x3a, 0x0e, 0xa5, pblendw<0xa5>, "PBLENDW a5"},
      {0x3a, 0x0e, 0x3c, pblendw<0x3c>, "PBLENDW 3c"},
      {0x3a, 0x42, 0x00, mpsadbw<0>, "MPSADBW 0"}, {0x3a, 0x42, 0x05, mpsadbw<5>, "MPSADBW 5"},
      {0x3a, 0x42, 0x07, mpsadbw<7>, "MPSADBW 7"},
      {0x3a, 0x21, 0x5a, insertps<0x5a>, "INSERTPS 5a", false}, {0x3a, 0x21, 0xe1, insertps<0xe1>, "INSERTPS e1", false},
  };
}

template <int imm> Vector roundps(const Vector&, const Vector& b, const Vector&) { return from(_mm_round_ps(f(b), imm)); }
template <int imm> Vector roundpd(const Vector&, const Vector& b, const Vector&) { return from(_mm_round_pd(d(b), imm)); }
template <int imm> Vector roundss(const Vector& a, const Vector& b, const Vector&) { return from(_mm_round_ss(f(a), f(b), imm)); }
template <int imm> Vector roundsd(const Vector& a, const Vector& b, const Vector&) { return from(_mm_round_sd(d(a), d(b), imm)); }
template <int imm> Vector dpps(const Vector& a, const Vector& b, const Vector&) { return from(_mm_dp_ps(f(a), f(b), imm)); }
template <int imm> Vector dppd(const Vector& a, const Vector& b, const Vector&) { return from(_mm_dp_pd(d(a), d(b), imm)); }

std::vector<Case> float_cases() {
  return {
      {0x3a, 0x08, 0x08, roundps<0x08>, "ROUNDPS nearest"}, {0x3a, 0x08, 0x09, roundps<0x09>, "ROUNDPS down"},
      {0x3a, 0x08, 0x0a, roundps<0x0a>, "ROUNDPS up"}, {0x3a, 0x08, 0x0b, roundps<0x0b>, "ROUNDPS truncate"},
      {0x3a, 0x09, 0x08, roundpd<0x08>, "ROUNDPD nearest"}, {0x3a, 0x09, 0x0b, roundpd<0x0b>, "ROUNDPD truncate"},
      {0x3a, 0x09, 0x0c, roundpd<0x0c>, "ROUNDPD mxcsr"},
      {0x3a, 0x0a, 0x09, roundss<0x09>, "ROUNDSS down"}, {0x3a, 0x0b, 0x0a, roundsd<0x0a>, "ROUNDSD up"},
      {0x3a, 0x40, 0xff, dpps<0xff>, "DPPS ff"}, {0x3a, 0x40, 0x71, dpps<0x71>, "DPPS 71"},
      {0x3a, 0x41, 0x31, dppd<0x31>, "DPPD 31"}, {0x3a, 0x41, 0x13, dppd<0x13>, "DPPD 13"},
  };
}

Vector float_vector(bool single) {
  Vector v{};
  for (unsigned at = 0; at < 16; at += single ? 4 : 8) {
    const double value = std::ldexp(double(std::int64_t(rng() % 2000001) - 1000000), -int(rng() % 12));
    if (single) { const float x = float(value); std::memcpy(&v[at], &x, 4); }
    else std::memcpy(&v[at], &value, 8);
  }
  return v;
}

void run(Cpu& cpu, const Case& c, bool memory, const Vector& a, const Vector& b, const Vector& mask) {
  cpu.xmm[0] = mask;
  cpu.xmm[1] = a;
  cpu.xmm[2] = memory ? Vector{} : b;
  cpu.mxcsr = 0x1f80;
  if (memory) cpu.memory.write_block(data_address, b.data(), b.size());
  // With reg=1 and xmm0 as the mask, PBLENDVB/BLENDVP* keep xmm0 separate.
  retire(cpu, code(c.map, c.op, c.imm, memory), c.name);
  const auto expected = c.oracle(a, b, mask);
  check(cpu.xmm[1] == expected, std::string(c.name) + (memory ? " (memoria)" : " (registro)") + " differs from the host");
  ++native;
}
#endif

void portable(Cpu& cpu) {
  // PTEST: ZF from AND, CF from ANDN, the other arithmetic flags clear.
  cpu.xmm[1] = Vector{0x0f};
  cpu.xmm[2] = Vector{0xf0};
  cpu.eflags = 2U | arithmetic;
  retire(cpu, code(0x38, 0x17, -1, false), "PTEST");
  check((cpu.eflags & arithmetic) == Cpu::ZF, "PTEST disjoint vectors set only ZF");
  cpu.xmm[2] = Vector{0x0c};
  retire(cpu, code(0x38, 0x17, -1, false), "PTEST");
  check((cpu.eflags & arithmetic) == Cpu::CF, "PTEST contained vector sets only CF");
  // PEXTRQ/PINSRQ with REX.W and PEXTRB to a GPR, zero-extended.
  cpu.xmm[1] = Vector{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  cpu.regs[Cpu::EAX] = ~0ULL;
  retire(cpu, {0x66, 0x48, 0x0f, 0x3a, 0x16, 0xc8, 0x01}, "PEXTRQ rax, xmm1, 1");
  check(cpu.regs[Cpu::EAX] == 0x100f0e0d0c0b0a09ULL, "PEXTRQ high lane");
  cpu.regs[Cpu::EAX] = ~0ULL;
  retire(cpu, {0x66, 0x0f, 0x3a, 0x14, 0xc8, 0x05}, "PEXTRB eax, xmm1, 5");
  check(cpu.regs[Cpu::EAX] == 6, "PEXTRB zero-extends the GPR");
  cpu.regs[Cpu::EAX] = ~0ULL;
  retire(cpu, {0x66, 0x0f, 0x3a, 0x17, 0xc8, 0x02}, "EXTRACTPS eax, xmm1, 2");
  check(cpu.regs[Cpu::EAX] == 0x0c0b0a09ULL, "EXTRACTPS");
  cpu.regs[Cpu::EAX] = 0x1122334455667788ULL;
  retire(cpu, {0x66, 0x48, 0x0f, 0x3a, 0x22, 0xc8, 0x00}, "PINSRQ xmm1, rax, 0");
  check(cpu.xmm[1][0] == 0x88 && cpu.xmm[1][7] == 0x11 && cpu.xmm[1][8] == 9, "PINSRQ low lane");
  retire(cpu, {0x66, 0x0f, 0x3a, 0x20, 0xc8, 0x0f}, "PINSRB xmm1, eax, 15");
  check(cpu.xmm[1][15] == 0x88, "PINSRB");
  retire(cpu, {0x66, 0x0f, 0x3a, 0x22, 0xc8, 0x03}, "PINSRD xmm1, eax, 3");
  check(cpu.xmm[1][12] == 0x88 && cpu.xmm[1][15] == 0x55, "PINSRD");
  // MOVNTDQA from aligned memory.
  const Vector stored{9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
  cpu.memory.write_block(data_address, stored.data(), stored.size());
  retire(cpu, code(0x38, 0x2a, -1, true), "MOVNTDQA");
  check(cpu.xmm[1] == stored, "MOVNTDQA");
  // ROUNDSS of a signaling NaN: quieted, IE set; PE suppressed by imm bit 3.
  const std::uint32_t snan = 0x7f800001U;
  cpu.xmm[2] = Vector{};
  std::memcpy(cpu.xmm[2].data(), &snan, 4);
  cpu.mxcsr = 0x1f80;
  retire(cpu, code(0x3a, 0x0a, 0x08, false), "ROUNDSS snan");
  std::uint32_t out;
  std::memcpy(&out, cpu.xmm[1].data(), 4);
  check(out == 0x7fc00001U && (cpu.mxcsr & 0x3fU) == 1U, "ROUNDSS quiets SNaN and signals IE");
  // A missing 66 prefix is not SSE4.1.
  cpu.eip = code_address;
  cpu.fault.reset();
  const Bytes bad{0x0f, 0x38, 0x10, 0xca};
  cpu.memory.write_block(code_address, bad.data(), bad.size());
  check(cpu.step() == StepResult::Faulted, "PBLENDVB without 66 faults");
}
}  // namespace

int main() try {
  Cpu cpu{4U << 20};
  set_long_mode(cpu);
  portable(cpu);
  cpu.set_sse41_declared(true);
  cpu.regs[Cpu::EAX] = 1;
  cpu.regs[Cpu::ECX] = 0;
  retire(cpu, {0x0f, 0xa2}, "CPUID 1");
  check((cpu.regs[Cpu::ECX] >> 19) & 1U, "CPUID declares SSE4.1 when asked");
  cpu.set_sse41_declared(false);
  cpu.regs[Cpu::EAX] = 1;
  retire(cpu, {0x0f, 0xa2}, "CPUID 1");
  check(!((cpu.regs[Cpu::ECX] >> 19) & 1U), "CPUID keeps SSE4.1 undeclared by default");
#if NATIVE_SSE41
  for (const auto& c : integer_cases())
    for (unsigned n = 0; n < 400; ++n)
      for (bool memory : {false, true})
        if (!memory || c.memory) run(cpu, c, memory, random_vector(), random_vector(), random_vector());
  for (const auto& c : float_cases()) {
    const bool single = c.op == 0x08 || c.op == 0x0a || c.op == 0x40;
    for (unsigned n = 0; n < 400; ++n)
      for (bool memory : {false, true}) {
        if (memory && (c.op == 0x0a || c.op == 0x0b)) continue;
        run(cpu, c, memory, float_vector(single), float_vector(single), {});
      }
  }
#endif
  std::cout << "X86_SSE41_PASS checks=" << checks << " native_oracles=" << native << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << "X86_SSE41_FAIL " << error.what() << '\n';
  return 1;
}
