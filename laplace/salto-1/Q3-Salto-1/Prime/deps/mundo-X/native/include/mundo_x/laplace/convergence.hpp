#pragma once
#include "plan.hpp"

namespace mundo_x::laplace {
// Abstract interpretation of the last few transitions of a stream. The
// entering value of every feedback register may be ANY 64-bit word. When
// all possible histories coalesce, earlier words no longer influence the
// answer. Permissions for the entire prefix remain the memory owner's job.
struct Convergence {
  using U=std::uint64_t;
  struct Range {
    U lo,hi;
    bool single() const noexcept {return lo==hi;}
  };
  enum : unsigned { suffix=4 };
  unsigned ptr=16,counter=16,bytes=0,changed=0;
  std::array<bool,Plan::kMaxNodes> live{};
  bool infer(const Plan& plan) noexcept {
    const auto& l=plan.law();
    if(!plan.has_circuit() || !plan.can_run_ordered() || l.loads.size()!=1 || !l.stores.empty())return false;
    const auto& g=l.graph;
    const auto& word=g[l.loads[0]];
    auto reg=[&](Ref i){
      if(i==kNone || g[i].op!=Op::Input)return 16u;
      auto p=Place::from_key(g[i].imm);
      return p.space==Space::Register && p.bits==64?unsigned(p.index):16u;
    };
    auto cons=[&](Ref i,U v){return i!=kNone && g[i].op==Op::Const && g[i].imm==v;};
    ptr=reg(word.a);bytes=word.bits/8;
    if(ptr>=16 || !bytes || word.imm || g[l.taken].op!=Op::Not)return false;
    const auto& exit=g[g[l.taken].a];
    if(exit.op!=Op::Eq)return false;
    bool stream=false,contract=false;
    for(auto item:l.assigns)if(item.place.space==Space::Register){
      unsigned r=item.place.index;
      changed|=1u<<r;
      const auto& x=g[item.value];
      if(x.op!=Op::Add || x.bits!=64 || reg(x.a)!=r)continue;
      if(r==ptr && cons(x.b,bytes))stream=true;
      if(r!=ptr && cons(x.b,~U(0))){
        auto ends=[&](Ref a,Ref b){
          return (reg(a)==r && cons(b,1)) || (a==item.value && cons(b,0));
        };
        if(ends(exit.a,exit.b) || ends(exit.b,exit.a))counter=r;
      }
    }
    if(!stream || counter>=16)return false;
    live[l.taken]=live[l.loads[0]]=true;
    for(auto a:l.assigns)if(a.place.space==Space::Register)live[a.value]=true;
    for(Ref i=Ref(g.size());i-- > 0;)if(live[i]) {
      for(auto j:{g[i].a,g[i].b,g[i].c})if(j!=kNone)live[j]=true;
      contract|=g[i].op==Op::Shr || g[i].op==Op::And || g[i].op==Op::Select || g[i].op==Op::Mul;
    }
    return contract;
  }
  static Range advance(const Graph& g,const Node& n,const Range* v) noexcept {
    const auto mask=low_mask(n.bits);
    const auto arg=[&](Ref i)->Range{return i==kNone?Range{0,0}:v[i];};
    const auto a=arg(n.a),b=arg(n.b),c=arg(n.c);
    if(n.op==Op::Opaque || n.bits>64)return {0,mask};
    if(a.single() && b.single() && c.single()) {
      auto width=[&](Ref r){return r==kNone?0:g[r].bits;};
      const auto x=compute(n.op,n.bits,width(n.a),width(n.b),a.lo,b.lo,c.lo,n.imm)&mask;
      return {x,x};
    }
    switch(n.op) {
      case Op::Add: {
        const auto bottom=(a.lo+b.lo)&mask;
        const auto da=a.hi-a.lo,db=b.hi-b.lo;
        if(da<=mask-bottom && db<=mask-bottom-da)return {bottom,bottom+da+db};
        break;
      }
      case Op::Sub: {
        const auto bottom=(a.lo-b.hi)&mask;
        const auto da=a.hi-a.lo,db=b.hi-b.lo;
        if(da<=mask-bottom && db<=mask-bottom-da)return {bottom,bottom+da+db};
        break;
      }
      case Op::Not:return {mask-a.hi,mask-a.lo};
      case Op::ZeroExtend:return a;
      case Op::And:return {0,std::min(a.hi,b.hi)};
      case Op::Or:return {std::max(a.lo,b.lo),mask};
      case Op::Mul:if(!b.hi || a.hi<=mask/b.hi)return {a.lo*b.lo,a.hi*b.hi};break;
      case Op::Shr:if(b.single())return b.lo>=n.bits?Range{0,0}:Range{a.lo>>b.lo,a.hi>>b.lo};break;
      case Op::Extract:
        if(n.imm<64 && ((a.hi>>n.imm)<=mask))return {a.lo>>n.imm,a.hi>>n.imm};
        break;
      case Op::Select:
        if(a.single())return a.lo?b:c;
        return {std::min(b.lo,c.lo),std::max(b.hi,c.hi)};
      default:break;
    }
    // An overflow, unsupported operation or ambiguous branch loses
    // precision. Keep the entire interval, never a guessed endpoint.
    return {0,mask};
  }
  template<class State>
  bool project(const Plan& plan,State& state,unsigned steps,const U* words) const noexcept {
    if(steps<=suffix)return false;
    const auto& l=plan.law();
    const auto& g=l.graph;
    std::array<Range,16> regs;
    for(unsigned i=0;i<16;i++)regs[i]=(changed>>i&1)?Range{0,~U(0)}:Range{state[i],state[i]};
    const auto address=state[ptr]+U(steps-suffix)*bytes,count=state[counter]-(steps-suffix);
    regs[ptr]={address,address};regs[counter]={count,count};
    std::array<Range,Plan::kMaxNodes> v;
    for(unsigned k=0;k<suffix;k++) {
      for(Ref i=0;i<g.size();++i) if(live[i]) {
        const auto& n=g[i];
        if(n.op==Op::Input) {
          const auto p=Place::from_key(n.imm);
          v[i]=p.space==Space::Register && p.bits==64 && p.index<16?regs[p.index]:Range{0,low_mask(n.bits)};
        } else if(n.op==Op::Const)v[i]={n.imm,n.imm};
        else if(n.op==Op::Load){
          if(i!=l.loads[0])return false;
          v[i]={words[k],words[k]};
        } else v[i]=advance(g,n,v.data());
      }
      if(v[l.taken].lo!=1)return false;
      for(auto a:l.assigns)if(a.place.space==Space::Register)regs[a.place.index]=v[a.value];
    }
    for(auto v:regs)if(!v.single())return false;
    for(unsigned i=0;i<16;i++)state[i]=regs[i].lo;
    return true;
  }
};
}
