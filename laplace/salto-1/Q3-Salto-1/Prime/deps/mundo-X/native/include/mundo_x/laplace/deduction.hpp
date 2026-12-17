#pragma once
#include "plan.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <new>

namespace mundo_x::laplace {

// Synthesize the function of a previously unresolved register loop.
// The structural proof comes FIRST. Each live output bit can see only the
// same position of the input registers. Exhausting all 2^k rows therefore
// defines its value for every possible word, including inputs never seen by
// the guest. One word per output also captures immediate masks and upper
// 32-bit zeroing. Read-only parameters are variables, never training samples.
class DeducedLoop {
  using U=std::uint64_t;
  using Registers=Plan::RegisterView;
  static constexpr unsigned max_inputs=4, max_levels=16;
  using Row=std::array<U,max_inputs>;
  using Map=std::array<Row,1U<<max_inputs>;
  struct Domain {
    unsigned width=0, counter=0, writes=0, feedback=0, vars=0, inputs=0;
    std::array<unsigned,max_inputs> index{};
    std::array<Ref,16> outputs{};
    Ref left=kNone,right=kNone,next=kNone;
    Op test=Op::Eq;
    bool local=true,neg=false, left_moves=false, right_moves=false;
  } d_;
  const Plan& plan_;
  // Allocated only for a proved law. No global or thread-local guest state.
  std::unique_ptr<Map[]> powers_;
  unsigned retry_=0;
  unsigned ready_=0;
  explicit DeducedLoop(const Plan& plan,const Domain& d):d_(d),plan_(plan){}
  static unsigned first(unsigned mask) noexcept {return unsigned(__builtin_ctz(mask));}

  static bool domain(const Plan& plan,Domain& d) noexcept {
    if(plan.reject()!=Plan::Reject::NoDomain || !plan.can_run_ordered() || !plan.has_circuit())return false;
    const auto& l=plan.law();
    const auto& g=l.graph;
    if(l.effects || !l.loads.empty() || !l.stores.empty() || l.taken==kNone ||
       !l.complete || g.size()>Plan::kMaxNodes)return false;
    for(const auto& a:l.assigns) if(a.place.space==Space::Register) {
      if(a.place.index>=16 || a.place.bits!=64 || (d.writes&(1u<<a.place.index)))return false;
      d.writes|=1u<<a.place.index; d.outputs[a.place.index]=a.value;
    }
    std::array<unsigned,Plan::kMaxNodes> deps;
    std::array<bool,Plan::kMaxNodes> local;
    for(Ref i=0;i<g.size();++i){
      const auto& n=g[i];
      unsigned sources=0; bool per_bit=true;
      for(auto x:{n.a,n.b,n.c}) if(x!=kNone) {
        if(x>=i)return false;
        sources|=deps[x]; per_bit=per_bit && local[x];
      }
      if(n.op==Op::Input){
        const auto p=Place::from_key(n.imm);
        if(p.space==Space::Register && p.index<16 && p.bits==64)sources|=1U<<p.index;
        else per_bit=false;
      }
      deps[i]=sources;
      local[i]=per_bit && (!sources || n.op==Op::Input || n.op==Op::Xor || n.op==Op::Not ||
          n.op==Op::And || n.op==Op::Or || n.op==Op::ZeroExtend || (n.op==Op::Extract && n.imm==0));
    }
    // The exit is a separate single-register recurrence. Neither data
    // feedback nor an unchecked earlier predicate may determine the exit.
    d.neg=g[l.taken].op==Op::Not;
    const auto& t=g[d.neg?g[l.taken].a:l.taken];
    if(t.op!=Op::Eq && t.op!=Op::Slt && t.op!=Op::Ult)return false;
    d.test=t.op; d.left=t.a; d.right=t.b; d.width=g[t.a].bits;
    if((d.width!=32 && d.width!=64) || g[t.b].bits!=d.width)return false;
    const auto control=d.writes&(deps[t.a]|deps[t.b]);
    if(!control || (control&(control-1)))return false;
    d.counter=first(control);
    auto variable=[&](Ref i){
      if(g[i].bits!=d.width)return false;
      if(d.width==32){
        if(g[i].op!=Op::Extract || g[i].imm)return false;
        i=g[i].a;
      }
      return g[i].op==Op::Input &&
        Place::from_key(g[i].imm)==Place{Space::Register,std::uint16_t(d.counter),64};
    };
    d.next=d.outputs[d.counter];
    if(d.width==32){
      if(g[d.next].op!=Op::ZeroExtend || g[g[d.next].a].bits!=32)return false;
      d.next=g[d.next].a;
    }
    const auto& u=g[d.next];
    if(u.op!=Op::Add && u.op!=Op::Sub)return false;
    if(!((variable(u.a) && !(deps[u.b]&d.writes)) ||
         (u.op==Op::Add && variable(u.b) && !(deps[u.a]&d.writes))))return false;
    for(auto p:{t.a,t.b})if((deps[p]&d.writes) && p!=d.next && !variable(p))return false;
    d.left_moves=(deps[t.a]&control)!=0; d.right_moves=(deps[t.b]&control)!=0;
    for(auto m=d.writes;m;m&=m-1)d.feedback|=deps[d.outputs[first(m)]];
    d.feedback&=d.writes&~control;
    if(!d.feedback)return false;
    for(auto m=d.feedback;m;m&=m-1){
      const auto expr=d.outputs[first(m)];
      if(deps[expr]&control)return false;
      d.local=d.local && local[expr];
      d.vars|=deps[expr];
    }
    d.vars|=d.feedback;
    // Non-local operations (carries, shifts, etc.) need a different proof.
    // Once invariant parameters are fixed, the complete feedback tuple
    // determines its own successor independently of the loop counter.
    if(!d.local || unsigned(__builtin_popcount(d.vars))>max_inputs) {
      d.local=false;
      d.vars=d.feedback;
    }
    for(auto m=d.vars;m;m&=m-1){
      if(d.inputs==max_inputs)return false;
      d.index[d.inputs++]=first(m);
    }
    return d.inputs!=0;
  }

  struct Eval {
    std::array<U,Plan::kMaxNodes> v;
    std::array<bool,Plan::kMaxNodes> ok;
  };
  bool evaluate(const Registers& r,Eval& e) const noexcept {
    const auto& l=plan_.law();
    l.graph.evaluate([&](Place p,U& out){
      if(p.space!=Space::Register||p.index>=16||p.bits!=64)return false;
      out=r[p.index];return true;
    },[](U,unsigned,unsigned,U&){return false;},e.v.data(),e.ok.data());
    for(auto m=d_.writes;m;m&=m-1)if(!e.ok[d_.outputs[first(m)]])return false;
    return e.ok[l.taken] && e.ok[d_.left] && e.ok[d_.right] && e.ok[d_.next];
  }
  bool infer() noexcept {
    if(!powers_)powers_.reset(new(std::nothrow) Map[max_levels]);
    if(!powers_)return false;
    Eval e;
    Registers input{};
    for(unsigned mask=0;mask<(1u<<d_.inputs);++mask){
      for(unsigned j=0;j<d_.inputs;++j)input[d_.index[j]]=U(0)-U((mask>>j)&1);
      if(!evaluate(input,e))return false;
      auto& row=powers_[0][mask];
      for(unsigned j=0;j<d_.inputs;++j){
        const auto r=d_.index[j];
        row[j]=(d_.feedback&(1u<<r))?e.v[d_.outputs[r]]:input[r];
      }
    }
    ready_=1;
    return true;
  }
  Row apply(const Map& f,const Row& x) const noexcept {
    // Demultiplex the 64 independent bit positions in parallel.
    std::array<U,1U<<max_inputs> pick;
    pick[0]=~U{0};
    for(unsigned j=0;j<d_.inputs;++j)
      for(unsigned i=0;i<(1u<<j);++i){
        pick[i+(1u<<j)]=pick[i]&x[j]; pick[i]&=~x[j];
      }
    Row y{};
    for(unsigned i=0;i<(1u<<d_.inputs);++i)if(pick[i])
      for(unsigned j=0;j<d_.inputs;++j)y[j]|=pick[i]&f[i][j];
    return y;
  }
  void extend(unsigned level) noexcept {
    while(ready_<=level){
      const auto& f=powers_[ready_-1];
      for(unsigned i=0;i<(1u<<d_.inputs);++i)powers_[ready_][i]=apply(f,f[i]);
      ++ready_;
    }
  }
  unsigned allowed(const Registers& regs,Eval& e,unsigned grant,U& delta) const noexcept {
    if(!evaluate(regs,e))return 0;
    const auto a=e.v[d_.left],b=e.v[d_.right];
    delta=(e.v[d_.next]-regs[d_.counter])&low_mask(d_.width);
    const U da=d_.left_moves?delta:0,db=d_.right_moves?delta:0;
    U taken=~U{0};
    if(d_.test==Op::Eq) {
      if(d_.neg)taken=first_multiple(da-db,b-a,d_.width).value_or(~U{0});
      else taken=a!=b?0:da!=db?1:~U{0};
    } else if(!db) {
      taken=rounds_in_order(d_.neg?Order::AboveOrEqual:Order::Below,d_.test==Op::Slt,a,da,b,d_.width);
    } else if(!da) {
      taken=rounds_in_order(d_.neg?Order::BelowOrEqual:Order::Above,d_.test==Op::Slt,b,db,a,d_.width);
    } else return 0;
    return 1+unsigned(std::min<U>(taken,std::min(grant,1u<<max_levels)-1));
  }

  // Learn the preperiod and period of a new input from exact tuple
  // equality, never a hash. Iterate only in private registers. A finite
  // sample without an exact recurrence authorizes no jump. The deterministic
  // transition cannot see memory, time, flags, counter or previous scratches.
  bool orbit(Registers& r,unsigned n,Eval& e,unsigned& probes) const noexcept {
    constexpr unsigned cap=32;
    std::array<Row,cap> seen;
    Row key{};
    for(unsigned i=0;i<d_.inputs;++i)key[i]=r[d_.index[i]];
    for(unsigned t=0;t<cap;++t) {
      seen[t]=key;
      if(!evaluate(r,e))return false;
      ++probes;
      for(unsigned i=0;i<d_.inputs;++i) {
        const auto reg=d_.index[i];
        r[reg]=key[i]=e.v[d_.outputs[reg]];
      }
      for(unsigned start=0;start<=t;++start)if(key==seen[start]) {
        const auto period=t+1-start;
        const auto& answer=seen[start+(n-start)%period];
        for(unsigned i=0;i<d_.inputs;++i)r[d_.index[i]]=answer[i];
        return true;
      }
    }
    return false;
  }

 public:
  struct Work { unsigned rows=0,squares=0,levels=0,independent=0;bool reuse=false;unsigned cycles=0,probes=0; };
  static std::unique_ptr<DeducedLoop> compile(const Plan& p) noexcept {
    Domain d;
    if(!domain(p,d))return {};
    return std::unique_ptr<DeducedLoop>(new(std::nothrow) DeducedLoop(p,d));
  }
  DeducedLoop(const DeducedLoop&)=delete;
  DeducedLoop& operator=(const DeducedLoop&)=delete;

  bool resolve(Plan::Wave& wave,unsigned lanes,unsigned grant,Work& cost) noexcept {
    if(!lanes || lanes>AffineLanes::width || grant<32)return false;
    if(!d_.local && grant<128)return false;
    if(retry_) { --retry_; return false; }
    std::array<U,AffineLanes::width> delta;
    std::array<unsigned,AffineLanes::width> limit;
    unsigned levels=0,independent=0;
    Eval e;
    for(unsigned i=0;i<lanes;++i){
      limit[i]=allowed(wave.states[i],e,grant,delta[i]);
      if(limit[i]<(d_.local?32u:128u))return false;
      const unsigned high=31u-unsigned(__builtin_clz(limit[i]-2));
      independent+=high; levels=std::max(levels,high+1);
    }
    const unsigned prior=ready_;
    if(d_.local && !prior && !infer())return false;
    const auto old=ready_;
    if(d_.local) extend(levels-1);
    unsigned probes=0;
    std::array<Registers,AffineLanes::width> projected;
    for(unsigned i=0;i<lanes;++i) {
      auto work=wave.states[i];
      const auto n=limit[i]-2;
      if(d_.local) {
        Row r{};
        for(unsigned j=0;j<d_.inputs;++j)r[j]=work[d_.index[j]];
        for(unsigned m=n;m;m&=m-1)r=apply(powers_[first(m)],r);
        for(unsigned j=0;j<d_.inputs;++j)work[d_.index[j]]=r[j];
      } else if(!orbit(work,n,e,probes)) {
        // Bound the cost of successive misses at this exact code site.
        retry_=15;
        return false;
      }
      work[d_.counter]=(work[d_.counter]+U(n)*delta[i])&low_mask(d_.width);
      // One exact evaluation restores transient outputs before the last
      // architectural round, which the caller owns (flags, RIP, events).
      if(!evaluate(work,e)||!e.v[plan_.law().taken])return false;
      for(unsigned m=d_.writes;m;m&=m-1)work[first(m)]=e.v[d_.outputs[first(m)]];
      projected[i]=work;
    }
    for(unsigned i=0;i<lanes;++i){wave.states[i]=projected[i];wave.rounds[i]=limit[i];}
    wave.mask=(1u<<lanes)-1;
    wave.squares=ready_-old; wave.levels=d_.local?levels:0; wave.independent_squares=d_.local?independent:0;
    cost={(!d_.local || prior)?0u:1u<<d_.inputs,ready_-old,wave.levels,
          wave.independent_squares,bool(prior),d_.local?0u:lanes,probes};
    return true;
  }
};
} // namespace mundo_x::laplace
