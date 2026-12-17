#include "pc_machine.hpp"
#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Word = std::uint64_t;
using Bytes = std::vector<std::uint8_t>;
constexpr Word code = 0x40000, data = 0x50000;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Guests {
  std::unique_ptr<PcMachine> off = std::make_unique<PcMachine>(4U << 20);
  std::unique_ptr<PcMachine> on = std::make_unique<PcMachine>(4U << 20);
  Cpu& ref = off->cpu;
  Cpu& q = on->cpu;
  Word calls = 0, steps = 0, fallbacks = 0;

  Guests() {
    for (auto* m : {off.get(), on.get()}) {
      m->cpu.enable_quantum_x86(false);
      m->boot_long_mode_demo();
      m->run(4000);
      require(m->cpu.is_long_mode() && m->cpu.halted && !m->cpu.fault,
              "guest did not reach the end of the long-mode demo");
      m->cpu.halted = false;
      m->cpu.enable_quantum_x86(m == on.get());
    }
  }

  void load(Word ip, const Bytes& bytes) {
    for (auto* c : {&ref, &q}) c->memory.write_block(ip, bytes.data(), bytes.size());
  }

  void setup(Word ip, Word a, Word b, unsigned flags) {
    for (auto* c : {&ref, &q}) {
      c->eip = ip;
      c->eflags = flags;
      c->regs[Cpu::EAX] = a;
      c->regs[Cpu::EBX] = b;
    }
  }

  void step(Word next_ip, unsigned expected_calls = 1) {
    const auto before = q.quantum_x86_stats();
    const auto disabled = ref.quantum_x86_stats();
    const auto retired = q.instructions;
    require(ref.step() == StepResult::Executed && q.step() == StepResult::Executed,
            "guest instruction failed");
    const auto after = q.quantum_x86_stats();
    const auto count = after.alu_calls - before.alu_calls;
    calls += count;
    fallbacks += after.fallbacks - before.fallbacks;
    ++steps;
    require(ref.quantum_x86_stats().alu_calls == disabled.alu_calls,
            "disabled reference used the quantum ALU");
    require(!q.halted && !ref.halted && !q.fault && !ref.fault &&
            q.instructions == retired + 1 && q.instructions == ref.instructions &&
            q.eip == ref.eip && q.eip == next_ip && q.regs == ref.regs &&
            q.eflags == ref.eflags && q.segments == ref.segments && q.xmm == ref.xmm,
            "different guest registers, EFLAGS, RIP or retirement");
    require(count == expected_calls && fallbacks == 0,
            "missing, extra or fallback quantum ALU call");
  }
};

// Independently derive signed overflow and nibble carry/borrow in a wider
// domain. The CPU deliberately preserves AF on logical instructions.
void check_arithmetic(const Cpu& cpu, unsigned op, unsigned bits, Word a, Word b,
                      unsigned flags) {
  const Word mask = UINT64_MAX >> (64 - bits);
  const Word sign = Word{1} << (bits - 1);
  a &= mask;
  b &= mask;
  if (op == 1 || op == 4 || op == 6) {
    require(!cpu.flag(Cpu::CF) && !cpu.flag(Cpu::OF) &&
            cpu.flag(Cpu::AF) == bool(flags & Cpu::AF), "logical flags");
    return;
  }
  using Wide = __int128;
  const auto signed_value = [sign](Word x) { return Wide(x ^ sign) - Wide(sign); };
  const Wide carry = (op == 2 || op == 3) && (flags & Cpu::CF);
  const bool subtract = op == 3 || op == 5 || op == 7;
  const int dir = subtract ? -1 : 1;
  const Wide result = Wide(a) + dir * (Wide(b) + carry);
  const Wide low = Wide(a & 15) + dir * (Wide(b & 15) + carry);
  const Wide s = signed_value(a) + dir * (signed_value(b) + carry);
  require(cpu.flag(Cpu::CF) == (result < 0 || result > Wide(mask)) &&
          cpu.flag(Cpu::AF) == (low < 0 || low > 15) &&
          cpu.flag(Cpu::OF) == (s < -Wide(sign) || s >= Wide(sign)),
          "independent carry, auxiliary carry or overflow check");
}

void matrix(Guests& pair) {
  std::mt19937_64 rng(0x1321516);
  constexpr const char* names[] = {"ADD","OR","ADC","SBB","AND","SUB","XOR","CMP"};
  for (unsigned bits : {8U, 16U, 32U, 64U}) {
    const Word high = Word{1} << (bits - 1), mask = UINT64_MAX >> (64 - bits);
    for (unsigned op = 0; op < 8; ++op) {
      Bytes prefix;
      if (bits == 16) prefix.push_back(0x66);
      if (bits == 64) prefix.push_back(0x48);
      auto rr = prefix;
      rr.insert(rr.end(), {std::uint8_t(8 * op + (bits != 8)), 0xd8}); // A op B
      auto imm = prefix;
      imm.insert(imm.end(), {std::uint8_t(bits == 8 ? 0x80 : 0x83),
                             std::uint8_t(0xc0 + 8 * op), 0x80}); // A op -128
      pair.load(code, rr);
      pair.load(code + 16, imm);
      for (unsigned cf : {0U, 1U}) {
        std::array<std::pair<Word,Word>,20> cases{{
            {0,0}, {0,1}, {1,0}, {15,1}, {16,1}, {mask,1}, {mask,mask},
            {high - 1,1}, {high,1}, {high,high}, {high - 1,high - 1}, {0,high}}};
        for (unsigned i = 12; i < cases.size(); ++i) cases[i] = {rng(), rng()};
        for (unsigned i = 0; i <= cases.size(); ++i) {
          const bool immediate = i == cases.size();
          auto [a,b] = immediate ? std::make_pair(high, Word(-128)) : cases[i];
          // Detect missing 32-bit zero extension or clobbered high bits after
          // an 8/16-bit write, including a CMP that must preserve all bits.
          a |= 0xb39e5fc81a72d604ULL & ~mask;
          const unsigned flags = 2 | cf | Cpu::DF | ((i & 1) ? Cpu::AF | Cpu::OF : 0);
          const Word ip = immediate ? code + 16 : code;
          pair.setup(ip, a, b, flags);
          try {
            pair.step(ip + (immediate ? imm.size() : rr.size()));
            check_arithmetic(pair.q, op, bits, a, b, flags);
            if (op == 7) require(pair.q.regs[Cpu::EAX] == a, "CMP wrote its destination");
          } catch (...) {
            std::cerr << names[op] << " bits=" << bits << " CF=" << cf << " case=" << i
                      << " a=" << a << " b=" << b << '\n';
            throw;
          }
        }
      }
    }
  }
}

void memory_branch(Guests& pair) {
  // ADC [RSI],RBX followed by JC +2. Exercise both exits from guest RAM.
  pair.load(code, {0x48,0x11,0x1e,0x72,0x02,0x90,0x90,0x90});
  for (Word old : {Word(UINT64_MAX), Word(INT64_MAX)}) {
    pair.setup(code, 0, 0, 2 | Cpu::CF);
    for (auto* c : {&pair.ref, &pair.q}) {
      c->regs[Cpu::ESI] = data;
      c->write64(data, old);
    }
    pair.step(code + 3);
    require(pair.q.read64(data) == old + 1 && pair.ref.read64(data) == old + 1,
            "incorrect ADC memory result");
    pair.step(code + (old == UINT64_MAX ? 7 : 5), 0);
  }
}

void real_mode(Guests& pair) {
  constexpr Word ip = 0x7c00;
  for (auto* c : {&pair.ref, &pair.q}) {
    c->reset(0, ip);
    c->enable_quantum_x86(c == &pair.q);
    require(std::string(c->mode_name()) == "real16", "real16 reset failed");
  }
  pair.load(ip, {0x15,0x00,0x00}); // ADC AX,0
  pair.setup(ip, 0xffff, 0, 2 | Cpu::CF);
  pair.step(ip + 3);
  require(pair.q.regs[Cpu::EAX] == 0 && pair.q.flag(Cpu::CF) && pair.q.flag(Cpu::AF) &&
          pair.q.flag(Cpu::ZF) && !pair.q.flag(Cpu::OF), "16-bit ADC wraparound");
}
} // namespace

int main() {
  try {
    Guests pair;
    matrix(pair);
    const auto matrix_calls = pair.calls;
    memory_branch(pair);
    real_mode(pair);
    std::cout << "QUANTUM_X86_GUEST_PASS op_width_carry=64 matrix_calls=" << matrix_calls
              << " extra_alu_calls=" << pair.calls - matrix_calls
              << " branch_steps=2 steps=" << pair.steps << " alu_calls=" << pair.calls
              << " fallbacks=" << pair.fallbacks << " differences=0\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_GUEST_FAIL " << e.what() << '\n';
    return 1;
  }
}
