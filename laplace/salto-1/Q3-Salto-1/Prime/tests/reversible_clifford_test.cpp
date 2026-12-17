#include "pc_machine.hpp"
#include "mundo_x/infinite_core.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using Core = mundo_x::InfiniteCore;
using Gates = std::vector<Core::Gate>;
using Word = std::uint64_t;
using Registers = std::array<Word, 16>;
namespace x86 = cosmic_pc::ether_arm64;
constexpr unsigned A = 0, Counter = 1, B = 3;

void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

std::string wire(unsigned reg, unsigned bit) {
  return std::to_string(64 * reg + bit);
}

// The data circuit excludes the counter, zero extension and the final x86 flags.
// Check the one-round gates independently of the powered register projection.
void verify(unsigned width) {
  constexpr std::uint8_t wide[] = {
      0x48,0x31,0xd8,       // XOR RAX,RBX
      0x48,0xc1,0xc0,0x01,  // ROL RAX,1
      0x48,0x83,0xf0,0x03,  // XOR RAX,3
      0x48,0xc1,0xcb,0x03,  // ROR RBX,3
      0x48,0x83,0xe9,0x01,  // SUB RCX,1
      0x75,0xeb};           // JNZ start
  constexpr std::uint8_t narrow[] = {
      0x31,0xd8, 0xc1,0xc0,0x01, 0x83,0xf0,0x03, 0xc1,0xcb,0x03,
      0xff,0xc9, 0x75,0xf1}; // Same data operations on EAX/EBX, DEC ECX, JNZ start
  const unsigned length = width == 64 ? sizeof(wide) : sizeof(narrow);
  const auto block = x86::decode(width == 64 ? wide : narrow, length, 0x1000);
  check(block.size == length && block.count == 6 && block.target == 0x1000,
        "unexpected x86 decode");
  x86::ReversibleLoop plan;
  check(plan.compile(block), "reversible body rejected");
  Gates forward;
  const auto data_wire = [width](unsigned id) {
    return (id / 64 == A || id / 64 == B) && id % 64 < width;
  };
  plan.for_each_gate([&](char op, unsigned a, unsigned b) {
    check(data_wire(a), "gate outside data registers");
    const auto x = std::to_string(a);
    if (op == 'X') {
      forward.push_back({'X', x, {}});
      return;
    }
    check((op == 'C' || op == 'S') && a != b && data_wire(b), "invalid two-wire gate");
    const auto y = std::to_string(b);
    forward.push_back({'C', x, y});
    if (op == 'S') {  // SWAP is three CNOTs. InfiniteCore's own 'S' means phase.
      forward.push_back({'C', y, x});
      forward.push_back({'C', x, y});
    }
  });
  check(!forward.empty(), "empty circuit");
  const Word mask = width == 64 ? UINT64_MAX : UINT32_MAX;
  unsigned checks = 0;
  const auto check_data = [&](const Core& core, const Registers& expected) {
    for (unsigned reg : {A, B}) {
      for (unsigned bit = 0; bit < width; ++bit) {
        const auto value = (expected[reg] >> bit) & 1;
        check(core.probability_one(wire(reg, bit)) == double(value),
              "non-deterministic or incorrect data bit");
        ++checks;
      }
    }
  };
  constexpr std::array<std::pair<Word,Word>,4> inputs{{
      {0, 0}, {UINT64_MAX, 1}, {0x8000000080000000ULL, 0xffffffff00000007ULL},
      {0x37ac58f32e90b4c1ULL, 0xa2c95e57d4bef380ULL}}};
  for (const auto& input : inputs) {
    Registers start{};
    start[A] = input.first;
    start[B] = input.second;
    start[Counter] = 11;
    start[15] = 0x123456789abcdef0ULL;
    Registers tail{};
    constexpr unsigned limit = 8;
    check(plan.project(start.data(), limit, tail) == limit, "incorrect projection horizon");
    Core core;
    Gates load;
    for (unsigned reg : {A, B})
      for (unsigned bit = 0; bit < width; ++bit)
        if ((start[reg] >> bit) & 1) load.push_back({'X', wire(reg, bit), {}});
    core.apply(load);
    Registers ref = start;
    for (unsigned n = 1; n < limit; ++n) {
      core.apply(forward);
      const Word v = (ref[A] ^ ref[B]) & mask, b = ref[B] & mask;
      ref[A] = (((v << 1) | (v >> (width - 1))) ^ 3) & mask;
      ref[B] = ((b >> 3) | (b << (width - 3))) & mask;
      --ref[Counter];
      if (n == 1 || n + 1 == limit) check_data(core, ref);
    }
    check(tail == ref, "projected registers differ from reference");
  }

  // H on B[0] creates two basis terms. XOR entangles them. Rotation moves
  // their differing bits, and XOR 3 flips A[1], giving the Bell state Psi+.
  Core coherent;
  const Gates prepare{{'H', wire(B, 0), {}}};
  coherent.apply(prepare);
  coherent.apply(forward);
  const auto a = wire(A, 1), b = wire(B, width - 3);
  check(coherent.probability_one(a) == 0.5 && coherent.probability_one(b) == 0.5,
        "Bell marginals differ");
  check(coherent.expectation({{a, 'Z'}, {b, 'Z'}}) == -1.0, "missing ZZ anticorrelation");
  check(coherent.expectation({{a, 'X'}, {b, 'X'}}) == 1.0, "missing XX coherence");
  // Use separate commits so the gate normalizer cannot cancel U with its inverse.
  std::reverse(forward.begin(), forward.end());
  coherent.apply(forward);
  coherent.apply(prepare);
  check_data(coherent, Registers{});
  std::cout << "CLIFFORD_CHECK width=" << width << " basis_inputs=" << inputs.size()
            << " gates_per_round=" << forward.size() << " deterministic_bits=" << checks
            << " ZZ=-1 XX=1 inverse_zero=1\n";
}
} // namespace

int main() {
  try {
    verify(32);
    verify(64);
    std::cout << "REVERSIBLE_CLIFFORD_PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "REVERSIBLE_CLIFFORD_FAIL " << e.what() << '\n';
    return 1;
  }
}
