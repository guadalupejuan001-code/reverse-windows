#include "pc_machine.hpp"
#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Word = std::uint64_t;
using Byte = std::uint8_t;
constexpr Word code = 0x40000, target = 0x50000;
constexpr unsigned page = cosmic_pc::MemoryFabric::kPageSize, count = page / 8;
constexpr Word pattern = 0xa7185d02e3b960cfULL;
constexpr Word guard = 0x124b7d35dc6f8ea9ULL;
constexpr unsigned flags = 2 | Cpu::AF | Cpu::OF | Cpu::CF | Cpu::PF;
constexpr Byte guest[] = {
    0x66,0x0f,0xef,0xc1, // PXOR  XMM0,XMM1
    0x66,0x0f,0xeb,0xd3, // POR   XMM2,XMM3
    0x66,0x0f,0xdb,0xe5, // PAND  XMM4,XMM5
    0x66,0x0f,0xdf,0xf7, // PANDN XMM6,XMM7
    0x0f,0x57,0xc1,      // XORPS XMM0,XMM1
    0x66,0x0f,0x56,0xd3, // ORPD XMM2,XMM3
    0x0f,0x54,0xe5,      // ANDPS XMM4,XMM5
    0x66,0x0f,0x55,0xf7, // ANDNPD XMM6,XMM7
    0xf3,0x48,0xab,      // REP STOSQ
    0xf4};               // Stop before this instruction
static_assert(page == 4096 && code / page != target / page);

void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

void boot(PcMachine& m, bool enabled) {
  auto& c = m.cpu;
  c.enable_quantum_x86(false);
  c.memory.configure_seeded_field(0,1U<<20,true);
  m.boot_long_mode_demo();
  m.run(4000);
  check(c.is_long_mode() && c.halted && !c.fault, "long-mode startup");
  c.enable_page_translation_cache();
  c.cr4 |= 0x200U;  // CR4.OSFXSR
  c.cr0 &= ~0xcU;   // clear EM and TS
  c.halted = false;
  c.eip = code;
  c.eflags = flags;
  c.regs[Cpu::EAX] = pattern;
  c.regs[Cpu::EDI] = target;
  c.regs[Cpu::ECX] = count;
  for (unsigned r = 0; r < c.xmm.size(); ++r)
    for (unsigned i = 0; i < 16; ++i)
      c.xmm[r][i] = Byte(0x43 * r + 0x1d * i + 0xa3 + 7 * r * i);
  c.memory.write_block(code, guest, sizeof guest);
  c.write64(target - 8, guard);
  c.write64(target + page, ~guard);
  c.write64(target + 8, ~pattern);
  c.write64(target + page - 8, ~pattern);
  c.enable_quantum_x86(enabled);
}

void compare(const Cpu& ref, const Cpu& q, Word ip) {
  check(!ref.fault && !q.fault && !ref.halted && !q.halted &&
        ref.regs == q.regs && ref.xmm == q.xmm && ref.mxcsr == q.mxcsr &&
        ref.eflags == flags && q.eflags == flags &&
        ref.instructions == q.instructions && ref.eip == ip && q.eip == ip,
        "guest registers, flags, RIP or retirement differ");
}

void test() {
  auto a = std::make_unique<PcMachine>(4U << 20);
  auto b = std::make_unique<PcMachine>(4U << 20);
  boot(*a, false);
  boot(*b, true);
  auto& ref = a->cpu;
  auto& q = b->cpu;
  const Word start = q.instructions;
  auto expected = ref.xmm;
  auto regs = ref.regs;
  for (unsigned op = 0; op < 4; ++op) {
    for (unsigned i = 0; i < 16; ++i) {
      const unsigned x = expected[2 * op][i], y = expected[2 * op + 1][i];
      expected[2 * op][i] = Byte(op == 0 ? (x ^ y) : op == 1 ? (x | y) :
                                 op == 2 ? (x & y) : ((~x) & y));
    }
    check(ref.step() == StepResult::Executed && q.step() == StepResult::Executed,
          "SSE2 instruction failed");
    compare(ref, q, code + 4 * (op + 1));
    check(q.xmm == expected && q.regs == regs, "incorrect SSE2 output");
    check(q.quantum_x86_stats().simd == op + 1, "SSE2 bypassed simulation");
  }
  Word ip=code+16;
  for(unsigned op=0;op<4;++op) {
    for(unsigned i=0;i<16;++i) {
      const unsigned x=expected[2*op][i],y=expected[2*op+1][i];
      expected[2*op][i]=Byte(op==0?(x^y):op==1?(x|y):op==2?(x&y):((~x)&y));
    }
    check(ref.step()==StepResult::Executed && q.step()==StepResult::Executed,"logical SIMD");
    ip+=3+(op&1);
    compare(ref,q,ip);
    check(q.xmm==expected && q.quantum_x86_stats().simd==5+op,"SIMD bypass or mismatch");
  }
  for (auto* c : {&ref, &q}) {
    check(c->step() == StepResult::Executed && c->rep_batch_candidate(),
          "first REP STOSQ element");
    check(c->read64(target) == pattern && c->read64(target + 8) == ~pattern &&
          c->read64(target + page - 8) == ~pattern &&
          c->regs[Cpu::EDI] == target + 8 && c->regs[Cpu::ECX] == count - 1,
          "first STOSQ wrote outside its element");
  }
  compare(ref, q, ip);
  check(q.quantum_x86_stats().qrams == 0, "scalar store counted as a bulk transfer");
  for (auto* c : {&ref, &q}) {
    check(c->try_rep_batch(count - 1) == count - 1 &&
          c->last_rep_batch_bytes() == page - 8, "REP batch was incomplete");
    check(c->read64(target - 8) == guard && c->read64(target + page) == ~guard,
          "REP modified a neighbouring page");
  }
  compare(ref, q, code + sizeof guest - 1);
  regs[Cpu::ECX] = 0;
  regs[Cpu::EDI] = target + page;
  check(q.regs == regs && q.xmm == expected && q.instructions - start == count + 8,
        "incorrect state after REP");
  std::array<Byte,page> left{}, right{};
  ref.memory.read_block(target, left.data(), page);
  q.memory.read_block(target, right.data(), page);
  check(left == right, "different destination pages");
  for (unsigned i = 0; i < page; ++i)
    check(right[i] == Byte(pattern >> (8 * (i % 8))), "wrong little-endian store pattern");
  const auto& off = ref.quantum_x86_stats();
  const auto& on = q.quantum_x86_stats();
  check(!off.simd && !off.qrams && !off.peak_rule_qubits, "disabled simulator used");
  check(on.simd == 8 && on.qrams >= 1 && !on.fallbacks &&
        on.peak_rule_qubits == (page - 8) * 8, "unexpected simulator totals");
  std::cout << "QUANTUM_X86_MEMORY_PASS simd=" << on.simd << " qrams=" << on.qrams
            << " projected_bytes=" << page - 8 << " checked_bytes=" << page
            << " peak_rule_qubits=" << on.peak_rule_qubits
            << " steps=" << q.instructions - start << " differences=0\n";
}
} // namespace

int main() {
  try {
    test();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_MEMORY_FAIL " << e.what() << '\n';
    return 1;
  }
}
