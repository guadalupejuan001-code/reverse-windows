#include "x86_quantum_alu.hpp"
#include <mundo_x/compact_core.hpp>
#include <mundo_x/pauli_observer.hpp>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

namespace {
namespace qx = cosmic_pc::quantum_x86;
using U = std::uint64_t;
using I = __int128;
using Core = mundo_x::CompactCore;
using Observer = mundo_x_bridge::PauliObserver;
using Pauli = mundo_x_bridge::Pauli;

void check(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

void trial(U a, U b, unsigned bits, qx::Stats& stats) {
  const U mask = UINT64_MAX >> (64 - bits);
  const I x = a & mask, y = b & mask;
  for (unsigned cf = 0; cf < 2; ++cf) {
    const I expected[] = {x+y, x|y, x+y+cf, x-y-cf, x&y, x-y, x^y, x-y};
    for (unsigned op = 0; op < 8; ++op) {
      const auto prior=stats.phase_flips, graphs=stats.graphs;
      qx::Answer out;
      const I value = expected[op];
      const bool carry = value < 0 || value > I(mask);
      if (!qx::run(op, a, b, cf != 0, bits / 8, out, stats) ||
          out.value != (U(value) & mask) || out.carry != carry) {
        std::cerr << "op=" << op << " bits=" << bits << " cf=" << cf
                  << " a=" << a << " b=" << b << " result=" << out.value
                  << " carry=" << out.carry << '\n';
        throw std::runtime_error("ALU disagrees with wide integer reference");
      }
      // Reconstruct the unfused gate list and its carry plane independently.
      const bool logical=op==1 || op==4 || op==6;
      const bool sub=op==3 || op==5 || op==7;
      U right=U(y)^(sub?mask:0),left=U(x);
      const auto w=[](U v) {return unsigned(__builtin_popcountll(v));};
      unsigned z=0;
      if(op!=4)z+=w(left)+w(right);
      if(op!=6)z+=w(left&right);
      if(!logical) {
        const bool cin=((op==2 || op==3)&&cf)!=sub;
        bool c=cin;
        U generated=0;
        for(unsigned i=0;i<bits;++i){
          c=(((left>>i)&1)+((right>>i)&1)+c)>1;
          generated|=U(c)<<i;
        }
        z+=w(left^right)+cin+w(generated>>1);
        check(qx::detail::prefix(left^right,left&right,cin)==generated,"incorrect internal carries");
        check(qx::detail::gates(left^right,left&right,generated>>1)+cin==z,"portable counts");
        qx::Register<1> q;
        check(q.begin(bits),"unable to create carry graph");
        q.z(0,left^right);q.z(0,cin);q.inject_carries(generated);
        check(q.observe(0)==out.value,"unfused readout differs");
      }
      check(stats.phase_flips-prior==z && stats.graphs-graphs==(logical?1u:2u),
            "fused gate accounting");
    }
  }
}

void arithmetic() {
  qx::Stats stats{};
  for (unsigned a = 0; a < 256; ++a)
    for (unsigned b = 0; b < 256; ++b) trial(a,b,8,stats);
  check(stats.alu_calls == 1048576, "missing 8-bit calls");
  std::mt19937_64 random(0x58414c55);
  U expected = stats.alu_calls;
  for (unsigned bits : {16U, 32U, 64U}) {
    const U high = U{1} << (bits - 1), mask = UINT64_MAX >> (64 - bits);
    const U edges[] = {0,1,2,15,16,high-1,high,high+1,mask-1,mask,
                       0x5555555555555555ULL,0xaaaaaaaaaaaaaaaaULL,UINT64_MAX};
    for (U a : edges) for (U b : edges) {
      trial(a,b,bits,stats);
      expected += 16;
    }
    for (unsigned i = 0; i < 4096; ++i) {
      const U a = random(), b = random();
      trial(a,b,bits,stats);
      expected += 16;
    }
  }
  check(stats.alu_calls == expected && !stats.fallbacks, "missing circuit results");
  for (U count : stats.operations) check(count == expected/8, "incorrect op count");
  std::cout << "QUANTUM_ALU_PASS exhaustive8=1048576 wider=" << expected-1048576
            << " total=" << expected << " phase_counts=" << expected
            << " phase_flips=" << stats.phase_flips << " differences=0\n";
}

// Probe the graph's signed stabilizers on the actual tableau, before
// readout. A connected path has <Z_i> = 0 and |<Z_(i-1) X_i Z_(i+1)>| = 1.
// One or both endpoints of an edge may lie in another packed word.
void correlations(const Core& core, const qx::Register<32>& reg, bool initial) {
  const unsigned n = static_cast<unsigned>(core.qubits());
  Observer observer(core);
  std::string p(n, 'I');
  for (unsigned i = 0; i < n; ++i) {
    p[i]='Z';
    check(observer.expectation(Pauli::parse(p,n)) == 0.0, "biased graph marginal");
    p[i]='X';
    if (i) p[i-1]='Z';
    if (i+1<n) p[i+1]='Z';
    const double sign = observer.expectation(Pauli::parse(p,n));
    const bool bit = (reg.observe(i/64) >> (i%64)) & 1;
    check(sign == (bit ? -1.0 : 1.0), "incorrect graph phase or correlation");
    if (initial) check(!bit, "wrong graph background");
    p[i]='I';
    if (i) p[i-1]='I';
    if (i+1<n) p[i+1]='I';
  }
}

void graph(unsigned n) {
  qx::Register<32> reg;
  check(reg.begin(n), "register creation failed");
  Core core(n);
  for (unsigned i=0;i<n;++i) core.hadamard(i);
  for (unsigned i=1;i<n;++i) core.controlled_z(i-1,i);
  check(core.is_cluster_signature(1,n), "incorrect graph preparation");
  correlations(core,reg,true);
  const unsigned words=(n+63)/64;
  const auto gate=[&](bool x, unsigned w, U mask) {
    if (x) reg.x(w,mask); else reg.z(w,mask);
    for (unsigned bit=0;bit<64;++bit) if ((mask>>bit)&1) {
      const unsigned i=64*w+bit;
      if (x) core.pauli_x(i); else core.pauli_z(i);
    }
  };
  // Hit the chain endpoints and both sides of every word boundary.
  for (unsigned w=0;w<words;++w) {
    const unsigned last = n<64 ? n-1 : 63;
    gate(true,w,1|(U{1}<<last));
    gate(false,w,U{1}<<last);
  }
  correlations(core,reg,false);
  std::mt19937_64 random(0x4d554e444f58ULL + n);
  const U mask = n<64 ? (U{1}<<n)-1 : UINT64_MAX;
  for (unsigned w=0;w<words;++w) {
    gate(false,w,random() & mask);
    gate(true,w,random() & mask);
    gate(false,w,random() & mask);
  }
  correlations(core,reg,false);
  // Use the general Clifford simulator to perform the full decoding circuit.
  for (unsigned i=0;i<n;i+=2) core.hadamard(i);
  for (unsigned i=1;i<n;i+=2) {
    core.cnot(i,i-1);
    if (i+1<n) core.cnot(i,i+1);
  }
  for (unsigned i=1;i<n;i+=2) core.hadamard(i);
  core.canonicalize_computational_basis();
  for (unsigned w=0;w<words;++w) {
    U answer=0;
    for (unsigned k=0;k<64 && 64*w+k<n;++k)
      answer |= U(core.computational_basis_bit(64*w+k))<<k;
    check(reg.observe(w)==answer, "incorrect decoded word");
  }
  check(reg.begin(n), "register reset failed");
  for (unsigned w=0;w<words;++w) check(!reg.observe(w), "old phase after reset");
  std::cout << "COMPACT_CORE_PASS qubits=" << n << " tableau_bytes=" << core.state_bytes()
            << " signed_stabilizers=" << 3*n << " decoded_bits=" << n << '\n';
}
} // namespace

int main() {
  try {
    arithmetic();
    for (unsigned n : {16U,32U,64U,128U,256U,1024U,2048U}) graph(n);
    std::cout << "QUANTUM_X86_ALU_PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_ALU_FAIL " << e.what() << '\n';
    return 1;
  }
}
