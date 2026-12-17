#pragma once
#include "plan.hpp"

namespace mundo_x::laplace {

// A separate proof for recurrences that are not polynomial over Z/(2^w).
// After proving bit locality, each output bit is one of the four maps on a
// single bit (0, 1, identity, complement). Two symbolic extremes determine
// the truth table. Never infer bit locality from those two samples.
struct BitInduction {
  using U=std::uint64_t;
  template<class Registers>
  static unsigned resolve(const Plan& plan, Registers& state, unsigned grant, unsigned minimum=16) noexcept {
    if(grant<16 || state.size()<16 || !plan.can_run_ordered() || !plan.has_circuit())return 0;
    const auto& law=plan.law();
    const auto& g=law.graph;
    if(law.taken==kNone || !law.loads.empty() || !law.stores.empty() || g.size()>Plan::kMaxNodes)return 0;
    const bool neg=g[law.taken].op==Op::Not;
    const auto& test=g[neg?g[law.taken].a:law.taken];
    if(test.op!=Op::Eq && test.op!=Op::Slt && test.op!=Op::Ult)return 0;
    const unsigned bits=g[test.a].bits;
    if((bits!=32 && bits!=64) || bits!=g[test.b].bits)return 0;
    const U width=low_mask(bits);
    unsigned writes=0;
    std::array<Ref,16> outputs{};
    for(const auto& a:law.assigns)if(a.place.space==Space::Register) {
      if(a.place.index>=16 || a.place.bits!=64)return 0;
      writes|=1u<<a.place.index;outputs[a.place.index]=a.value;
    }
    // Sources outside 'writes' are invariants. A varying input may be
    // narrowed or zero-extended but must never cross a bit position.
    std::array<unsigned,Plan::kMaxNodes> dep;
    std::array<bool,Plan::kMaxNodes> local;
    for(Ref i=0;i<g.size();++i) {
      const auto& n=g[i];
      unsigned inputs=0;bool same=true;
      for(auto child:{n.a,n.b,n.c})if(child!=kNone) {
        inputs|=dep[child];same&=local[child];
      }
      if(n.op==Op::Input) {
        const auto p=Place::from_key(n.imm);
        if(p.space==Space::Register && p.index<16)inputs=writes&(1u<<p.index);
      }
      dep[i]=inputs;
      local[i]=!inputs || (same && (n.op==Op::Input || n.op==Op::And || n.op==Op::Or ||
               n.op==Op::Xor || n.op==Op::Not || n.op==Op::ZeroExtend ||
               (n.op==Op::Extract && !n.imm)));
    }
    const unsigned control=dep[test.a]|dep[test.b];
    if(!control || (control&(control-1)))return 0;
    const unsigned r=unsigned(__builtin_ctz(control));
    auto variable=[&](Ref i) {
      if(g[i].bits!=bits)return false;
      if(bits==32) {
        if(g[i].op!=Op::Extract || g[i].imm)return false;
        i=g[i].a;
      }
      return g[i].op==Op::Input && Place::from_key(g[i].imm)==Place{Space::Register,std::uint16_t(r),64};
    };
    Ref next=outputs[r];
    if(bits==32) {
      if(g[next].op!=Op::ZeroExtend || g[g[next].a].bits!=32)return 0;
      next=g[next].a;
    }
    const auto& update=g[next];
    if(update.op!=Op::Add && update.op!=Op::Sub)return 0;
    if(!((variable(update.a) && !dep[update.b]) ||
         (update.op==Op::Add && variable(update.b) && !dep[update.a])))return 0;
    for(auto x:{test.a,test.b})if(dep[x] && x!=next && !variable(x))return 0;
    unsigned feedback=0;
    for(unsigned m=writes;m;m&=m-1)feedback|=dep[outputs[__builtin_ctz(m)]];
    feedback&=~control;
    if(!feedback)return 0;
    for(unsigned m=feedback;m;m&=m-1) {
      const auto i=unsigned(__builtin_ctz(m)); const auto f=outputs[i];
      if(!local[f] || (dep[f]&~(1u<<i)))return 0;
    }

    std::array<U,Plan::kMaxNodes> value;
    std::array<bool,Plan::kMaxNodes> ok;
    auto work=state;
    auto evaluate=[&](){
      g.evaluate([&](Place p,U& x){
        if(p.space!=Space::Register || p.index>=16 || p.bits!=64)return false;
        x=work[p.index];return true;
      },[](U,unsigned,unsigned,U&){return false;},value.data(),ok.data());
      for(unsigned m=writes;m;m&=m-1)if(!ok[outputs[__builtin_ctz(m)]])return false;
      return ok[test.a] && ok[test.b];
    };
    if(!evaluate())return 0;
    const U delta=(value[next]-state[r])&width;
    const U a=value[test.a],b=value[test.b];
    const U da=dep[test.a]?delta:0,db=dep[test.b]?delta:0;
    U taken=~U(0);
    if(test.op==Op::Eq) {
      if(neg)taken=first_multiple(da-db,b-a,bits).value_or(~U(0));
      else taken=a!=b?0:da!=db?1:~U(0);
    } else if(!db)
      taken=rounds_in_order(neg?Order::AboveOrEqual:Order::Below,test.op==Op::Slt,a,da,b,bits);
    else if(!da)
      taken=rounds_in_order(neg?Order::BelowOrEqual:Order::Above,test.op==Op::Slt,b,db,a,bits);
    else return 0;
    const auto skip=unsigned(std::min<U>(taken,std::min(grant,256u)-1));
    if(skip<15 || skip+1<minimum)return 0;
    std::array<U,16> bias{};
    for(auto m=feedback;m;m&=m-1)work[__builtin_ctz(m)]=0;
    if(!evaluate())return 0;
    for(auto m=feedback;m;m&=m-1) {
      const auto i=__builtin_ctz(m);
      bias[i]=value[outputs[i]];work[i]=~U(0);
    }
    if(!evaluate())return 0;
    // Project to the penultimate state. Evaluate the full transition
    // there once, so even non-recurring scratch registers are exact.
    const U n=skip-1;
    for(auto m=feedback;m;m&=m-1) {
      const auto i=__builtin_ctz(m);
      U keep=bias[i]^value[outputs[i]];
      work[i]=(state[i]&keep)^(bias[i]&(~keep|(0-(n&1))));
    }
    work[r]=(state[r]+n*delta)&width;
    if(!evaluate() || !ok[law.taken] || !value[law.taken])return 0;
    for(unsigned m=writes;m;m&=m-1) {
      const auto i=__builtin_ctz(m);work[i]=value[outputs[i]];
    }
    state=work;
    return skip+1; // The actual final round still sets flags and RIP.
  }
};
} // namespace mundo_x::laplace
