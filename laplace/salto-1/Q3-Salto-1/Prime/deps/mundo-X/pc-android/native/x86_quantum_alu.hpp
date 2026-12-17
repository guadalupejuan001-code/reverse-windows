#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <mundo_x/ether_core.hpp>
#include <mundo_x/state/rule.hpp>

namespace cosmic_pc::quantum_x86 {
using Word=std::uint64_t;
using Rule=mundo_x::state::Rule;

// Compile the observable through the actual Ether frame once, not per bit.
// U = CZ_neighbors H_all. U^dagger Z_i U = X_i, and U^dagger X_i U
// is X_(i-1) Z_i X_(i+1). Thus the syndrome of a local Pauli needs
// only the three positions in this cone. The finite path cuts the last edge.
struct Cone {
  unsigned x=0,z=0;
  bool valid=false;
  Cone() noexcept {
    try {
      mundo_x::EtherCore ether;
      ether.h_all(); ether.cz_neighbors();
      auto mask=[&](char axis) {
        auto p=ether.pullback({{"1",axis}});
        unsigned bits=0;
        if(p.sign!=1) return 0u;
        for(const auto& t:p.terms) {
          if(t.address.size()!=1 || t.address[0]<'0' || t.address[0]>'2') return 0u;
          if(t.axis=='X') bits|=1u<<(t.address[0]-'0');
          else if(t.axis!='Z') return 0u;
        }
        return bits;
      };
      x=mask('X'); z=mask('Z');
      const auto k=ether.pullback({{"0",'X'},{"1",'Z'}});
      valid=x==5 && z==2 && k.sign==1 && k.terms.size()==1 &&
            k.terms[0].address=="0" && k.terms[0].axis=='Z';
    } catch(...) { valid=false; }
  }
  static const Cone& get() noexcept { static const Cone kernel; return kernel; }
};

// Exact stabilizer of an n-site line graph. No table of amplitudes.
// K_i=(-1)^sign_i Z_(i-1) X_i Z_(i+1), with open endpoints. The
// generators are independent. Missing neighbours are the identity.
// Reading qubit i after H(even), CX(odd->each even neighbour), H(odd)
// is precisely measuring K_i. Its deterministic value is its sign bit.
// Raw Z on the graph BEFORE decoding has probability 1/2 at every site.
// Only this closed family is represented. No approximation for other gates.
template<unsigned Words>
class Register {
  std::array<Word,Words> signs_;
  unsigned size_=0;
  Word last_=0;
  Word mask(unsigned i) const noexcept {return i+1==size_?last_:~Word(0);}
 public:
  bool begin(unsigned n) noexcept {
    size_=0;
    if(!n || n>Words*64u || !Cone::get().valid) return false;
    size_=(n+63)/64; last_=~Word(0)>>((64-n%64)%64);
    std::fill_n(signs_.data(),size_,Word(0));
    return true;
  }
  void z(unsigned i,Word bits) noexcept {
    if(i<size_) signs_[i]^=bits&mask(i);
  }
  void x(unsigned i,Word bits) noexcept {
    if(i>=size_) return;
    bits&=mask(i);
    const auto cone=Cone::get().x;
    if(cone&1) {
      if(i) signs_[i-1]^=bits<<63;
      signs_[i]^=bits>>1;
    }
    if(cone&4) {
      signs_[i]^=(bits<<1)&mask(i);
      if(i+1<size_) signs_[i+1]^=bits>>63;
    }
  }
  Word observe(unsigned i) const noexcept {return i<size_?signs_[i]:0;}
  // A transfer in the finite window. Use the X cone for the left
  // shift, correcting its right-moving partner and cutting lane edges.
  void inject_carries(Word carry_out) noexcept {
    x(0,carry_out);
    z(0,carry_out>>1);
  }
};

// Same frame with immutable phase rules for the QRAM interface. No writes
// to the source, no expansion of a seed or pattern when observing a slice.
class Field {
  Rule signs_;
 public:
  explicit Field(Rule basis):signs_(std::move(basis)) {
    if(!Cone::get().valid || !signs_.length() || signs_.length()>UINT64_MAX/8)
      throw std::invalid_argument("invalid Ether window");
  }
  Word qubits() const noexcept {return signs_.length()*8;}
  void z(const Rule& controls) { signs_=signs_.xored(controls); }
  void x(Word q) {
    if(q>=qubits()) throw std::out_of_range("X outside Ether window");
    auto next=signs_;
    auto flip=[&](Word bit) {
      std::uint8_t v;
      if(!next.read(bit/8,&v,1)) throw std::runtime_error("unavailable source");
      v^=std::uint8_t(1u<<(bit%8)); next=next.with_bytes(bit/8,&v,1);
    };
    if(q) flip(q-1);
    if(q+1<qubits()) flip(q+1);
    signs_=std::move(next);
  }
  const Rule& decoded() const noexcept {return signs_;}
};

// Counts are operator work, never extra x86 steps. Per-CPU maxima do not
// add. A joint graph is owned and counted once by its first participant.
struct Stats {
  Word alu_calls=0,fallbacks=0,alu_input_sites=0,phase_flips=0;
  Word loop_batches=0,loop_steps=0,simd=0,graphs=0,peak_qubits=0,peak_sign_bytes=0;
  Word joint_graphs=0,qrams=0,peak_rule_qubits=0;
  Word salto_batches=0,salto_steps=0,salto_max_degree=0;
  Word carry_batches=0,carry_steps=0,carry_data=0;
  Word window_batches=0,window_steps=0,window_copy_bytes=0,window_fill_bytes=0;
  std::array<Word,8> operations{};
  void graph(Word n) noexcept {
    ++graphs; peak_qubits=std::max(peak_qubits,n);
    peak_sign_bytes=std::max(peak_sign_bytes,(n+7)/8);
  }
  void add(const Stats& s) noexcept {
    alu_calls+=s.alu_calls; fallbacks+=s.fallbacks;
    alu_input_sites+=s.alu_input_sites; phase_flips+=s.phase_flips;
    loop_batches+=s.loop_batches; loop_steps+=s.loop_steps;
    simd+=s.simd; graphs+=s.graphs; joint_graphs+=s.joint_graphs;
    salto_batches+=s.salto_batches;salto_steps+=s.salto_steps;
    salto_max_degree=std::max(salto_max_degree,s.salto_max_degree);
    carry_batches+=s.carry_batches;carry_steps+=s.carry_steps;carry_data+=s.carry_data;
    window_batches+=s.window_batches; window_steps+=s.window_steps;
    window_copy_bytes+=s.window_copy_bytes; window_fill_bytes+=s.window_fill_bytes;
    qrams+=s.qrams;peak_rule_qubits=std::max(peak_rule_qubits,s.peak_rule_qubits);
    peak_qubits=std::max(peak_qubits,s.peak_qubits);
    peak_sign_bytes=std::max(peak_sign_bytes,s.peak_sign_bytes);
    for(unsigned i=0;i<8;++i) operations[i]+=s.operations[i];
  }
};

struct Answer {Word value=0; bool carry=false;};
inline unsigned weight(Word v) noexcept {return unsigned(__builtin_popcountll(v));}
template<unsigned N>
inline unsigned logic(Register<N>& reg,unsigned slot,unsigned op,Word a,Word b) noexcept {
  unsigned flips=0;
  if(op!=4) {reg.z(slot,a);reg.z(slot,b);flips=weight(a)+weight(b);}
  if(op!=6) {reg.z(slot,a&b);flips+=weight(a&b);}
  return flips;
}

// The scalar case is a pair of packed sign planes. Fusing the Z layers
// avoids filling and resetting a general Register twice per instruction.
// The gate count still describes the original program, before fusion.
namespace detail {
inline unsigned gates(Word p,Word g,Word correction) noexcept {
  // |a|+|b| = |a xor b|+2|a and b|. Add Z(G), Z(P) and the X correction.
  return 2*weight(p)+3*weight(g)+weight(correction);
}
#if defined(__x86_64__) && !defined(__POPCNT__) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("popcnt"))) inline unsigned gates_popcnt(Word p,Word g,Word c) noexcept {
  return 2*__builtin_popcountll(p)+3*__builtin_popcountll(g)+__builtin_popcountll(c);
}
__attribute__((target("popcnt"))) inline unsigned logical_popcnt(unsigned op,Word a,Word b) noexcept {
  if(op==6)return __builtin_popcountll(a)+__builtin_popcountll(b);
  if(op==4)return __builtin_popcountll(a&b);
  return __builtin_popcountll(a^b)+3*__builtin_popcountll(a&b);
}
#endif
inline unsigned phases(Word p,Word g,Word c) noexcept {
#if defined(__x86_64__) && !defined(__POPCNT__) && (defined(__GNUC__) || defined(__clang__))
  if(__builtin_cpu_supports("popcnt"))return gates_popcnt(p,g,c);
#endif
  return gates(p,g,c);
}
inline unsigned logical_phases(unsigned op,Word a,Word b) noexcept {
#if defined(__x86_64__) && !defined(__POPCNT__) && (defined(__GNUC__) || defined(__clang__))
  if(__builtin_cpu_supports("popcnt"))return logical_popcnt(op,a,b);
#endif
  return op==6?weight(a)+weight(b):op==4?weight(a&b):weight(a^b)+3*weight(a&b);
}

// G and P cannot both be set at a site. Consequently adding the carry
// seeds (G<<1 | cin) to P propagates each seed up to the next non-P site.
// Each changed P bit identifies an incoming carry. This computes the
// same prefix closure as the doubling network, with unsigned wrap at 64.
inline Word prefix(Word p,Word g,bool cin) noexcept {
  const Word seeds=(g<<1)|Word(cin);
  const Word incoming=p^(p+seeds);
  return g|(p&incoming);
}
} // namespace detail

// Precondition: the caller has validated the Ether cone and guest width.
// X affects both neighbors. Z on the lower neighbor cancels the unwanted
// term. Only the upper neighbor of each set carry survives in the result.
inline Answer fused(unsigned op,Word a,Word b,bool cin,unsigned bits,Word mask,
                    Stats& stats) noexcept {
  const bool logic_op=op==1 || op==4 || op==6;
  const unsigned n=logic_op?bits:2*bits;
  ++stats.alu_calls; ++stats.operations[op]; stats.alu_input_sites+=n;
  stats.graphs+=logic_op?1:2;
  if(n>stats.peak_qubits) {stats.peak_qubits=n;stats.peak_sign_bytes=n/8;}
  if(logic_op) {
    // Z(a) Z(b) and the joint controls are diagonal in this frame.
    stats.phase_flips+=detail::logical_phases(op,a,b);
    const Word signs=(op==4?0:(a^b))^(op==6?0:(a&b));
    return {signs,false};
  }
  const bool sub=op==3 || op==5 || op==7;
  const bool carry=((op==2 || op==3) && cin)!=sub;
  if(sub)b^=mask;
  const Word p=a^b,g=a&b;
  const Word out=detail::prefix(p,g,carry);
  stats.phase_flips+=detail::phases(p,g,out>>1)+unsigned(carry);
  const Word decoded=p^Word(carry)^((out<<1)&mask);
  return {decoded,bool((out>>(bits-1))&1)!=sub};
}

inline bool run(unsigned op,Word a,Word b,bool cin,unsigned bytes,
                Answer& out,Stats& stats) noexcept {
  if(op>7 || (bytes!=1 && bytes!=2 && bytes!=4 && bytes!=8) || !Cone::get().valid)return false;
  const unsigned bits=bytes*8;
  const Word mask=~Word(0)>>(64-bits);
  out=fused(op,a&mask,b&mask,cin,bits,mask,stats);
  return true;
}
} // namespace cosmic_pc::quantum_x86
