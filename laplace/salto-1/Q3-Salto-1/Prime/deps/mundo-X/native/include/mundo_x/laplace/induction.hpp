#pragma once
#include "plan.hpp"

namespace mundo_x::laplace {

// Infer a polynomial for each register in the binomial basis. Four rounds
// suggest coefficients. They never authorize a jump. The proof below checks
// the full transition identity in Z/(2^w), including overflow, for all n.
struct Induction {
  using U=std::uint64_t;
  static constexpr unsigned degree=4, bound=8, unknown=255;
  struct Formula {
    std::array<U,degree+1> c{};
    unsigned d=0;
    void fit(std::array<U,degree+1> a) noexcept {
      for(unsigned i=0;i<=degree;++i) {
        c[i]=a[0];
        if(c[i]) d=i;
        for(unsigned j=0;j<degree-i;++j) a[j]=a[j+1]-a[j];
      }
    }
    U at(unsigned n) const noexcept {
      // n <= 256. Binomial coefficients and their numerators fit in U.
      U sum=c[0], choose=1;
      for(unsigned i=1;i<=d && i<=n;++i) {
        choose=choose*(n-i+1)/i;
        sum+=c[i]*choose;
      }
      return sum;
    }
  };
  enum class Reason : unsigned { Domain, Memory, Predicate, Width, HighHalf,
    EarlyExit, Evaluation, ExitDegree, Degree, Identity, Moving, Short, Count };
  using Rejections=std::array<U,unsigned(Reason::Count)>;
  template<class Registers>
  static unsigned resolve(const Plan& plan, Registers& state, unsigned grant,
                          unsigned& fitted, Reason* why=nullptr) noexcept {
    const auto decline=[&](Reason r){if(why)*why=r;return 0u;};
    if(grant<16 || !plan.can_run_ordered() || !plan.has_circuit() || state.size()<16) return decline(Reason::Domain);
    const auto& law=plan.law();
    if(!law.loads.empty() || !law.stores.empty()) return decline(Reason::Memory);
    const auto& g=law.graph;
    const bool inverted=g[law.taken].op==Op::Not;
    const auto& test=g[inverted?g[law.taken].a:law.taken];
    if(test.op!=Op::Eq && test.op!=Op::Ult && test.op!=Op::Slt) return decline(Reason::Predicate);
    const auto bits=g[test.a].bits;
    if((bits!=32 && bits!=64) || g[test.b].bits!=bits)return decline(Reason::Width);
    const U modulus_mask=low_mask(bits);
    const auto rounds=std::min(grant,256u);
    std::array<U,Plan::kMaxNodes> v;
    std::array<bool,Plan::kMaxNodes> ok;
    auto work=state;
    auto evaluate=[&](){
      g.evaluate([&](Place p,U& x){
        if(p.space!=Space::Register || p.index>=16 || p.bits!=64) return false;
        x=work[p.index]; return true;
      },[](U,unsigned,unsigned,U&){return false;},v.data(),ok.data());
    };
    std::array<Formula,16> guess{};
    std::array<std::array<U,degree+1>,16> samples{};
    unsigned changed=0,inputs=0,highest=0;
    std::array<bool,Plan::kMaxNodes> live{};
    live[law.taken]=true;
    for(const auto& a:law.assigns)if(a.place.space==Space::Register)live[a.value]=true;
    for(Ref i=Ref(g.size());i-->0;)if(live[i])
      for(auto j:{g[i].a,g[i].b,g[i].c})if(j!=kNone)live[j]=true;
    for(Ref i=0;i<g.size();++i) if(live[i] && g[i].op==Op::Input) {
      auto r=Place::from_key(g[i].imm);
      if(r.space==Space::Register && r.index<16) inputs|=1u<<r.index;
    }
    for(const auto& a:law.assigns) if(a.place.space==Space::Register) changed|=1u<<a.place.index;
    const auto carried=changed&inputs;
    // A dword proof has no information about high bits. Admit only
    // zero-extended dword feedback and explicit low dword reads.
    if(bits==32)for(const auto& a:law.assigns)
      if(a.place.space==Space::Register && (carried>>a.place.index&1)) {
        const auto& v=g[a.value];
        if(v.op!=Op::ZeroExtend || g[v.a].bits!=32 || state[a.place.index]>modulus_mask)return decline(Reason::HighHalf);
      }
    for(unsigned n=0;n<=degree;n++) {
      for(auto mask=carried;mask;mask&=mask-1) {
        unsigned i=__builtin_ctz(mask);
        samples[i][n]=work[i];
      }
      if(n==degree) break;
      evaluate();
      if(!ok[law.taken] || !v[law.taken]) return decline(Reason::EarlyExit);
      for(const auto& a:law.assigns) if(a.place.space==Space::Register) {
        if(!ok[a.value]) return decline(Reason::Evaluation);
        work[a.place.index]=v[a.value];
      }
    }
    for(auto mask=carried;mask;mask&=mask-1) {
      unsigned i=__builtin_ctz(mask);
      guess[i].fit(samples[i]);
      if(bits==32){
        guess[i].d=0;
        for(unsigned k=0;k<=degree;k++)
          if((guess[i].c[k]&=modulus_mask))guess[i].d=k;
      }
      highest=std::max(highest,guess[i].d);
    }
    // A sample fit alone is unsound. Derive a rigorous upper bound on
    // degree after substituting the guesses into each expression. Refuse
    // data-dependent predicates, narrowing or operations outside this ring.
    std::array<unsigned,Plan::kMaxNodes> deg;
    const auto get=[&](Ref i){return i==kNone?0u:deg[i];};
    for(Ref i=0;i<g.size();++i) {
      const auto& k=g[i];
      const auto a=get(k.a), b=get(k.b), c=get(k.c);
      unsigned d=unknown;
      if(k.op==Op::Input) {
        auto r=Place::from_key(k.imm);
        if(r.space==Space::Register && r.index<16 && r.bits==64) d=guess[r.index].d;
      } else if(k.op!=Op::Opaque && k.op!=Op::Load) {
        if(!a && !b && !c) d=0;
        else if(bits==32 && k.op==Op::Extract && !k.imm && k.bits==32 && g[k.a].op==Op::Input)d=a;
        else if(bits==32 && k.op==Op::ZeroExtend && g[k.a].bits==32 && k.bits==64)d=a;
        else if(k.bits==bits && a<=bound && b<=bound && c<=bound) {
          if(k.op==Op::Add || k.op==Op::Sub) d=std::max(a,b);
          else if(k.op==Op::Not || (k.op==Op::Shl && b==0)) d=a;
          else if(k.op==Op::Mul && a+b<=bound) d=a+b;
          else if(k.op==Op::Select && a==0) d=std::max(b,c);
        }
      }
      deg[i]=d;
    }
    if(deg[test.a]>1 || deg[test.b]>1) return decline(Reason::ExitDegree);
    unsigned proof=std::max(1u,highest);
    for(const auto& a:law.assigns) if(a.place.space==Space::Register && (carried>>a.place.index&1))
      proof=std::max(proof,deg[a.value]);
    if(proof>bound) return decline(Reason::Degree);
    auto assign=[&](unsigned n){
      for(auto mask=carried;mask;mask&=mask-1) {
        unsigned i=__builtin_ctz(mask);
        work[i]=guess[i].at(n)&modulus_mask;
      }
    };
    U l=0,r=0,dl=0,dr=0;
    // A polynomial sequence of degree D has zero (D+1)st difference.
    // Equality at 0..D suffices even in a ring with zero divisors.
    work=state;
    for(unsigned i=0;i<=proof;++i) {
      assign(i);
      evaluate();
      if(!ok[test.a] || !ok[test.b]) return decline(Reason::Evaluation);
      if(!i) {l=v[test.a];r=v[test.b];}
      if(i==1) {dl=(v[test.a]-l)&modulus_mask;dr=(v[test.b]-r)&modulus_mask;}
      for(const auto& a:law.assigns) if(a.place.space==Space::Register && (carried>>a.place.index&1))
        if(!ok[a.value] || v[a.value]!=(guess[a.place.index].at(i+1)&modulus_mask)) return decline(Reason::Identity);
    }
    U taken=~U(0);
    if(test.op==Op::Eq) {
      if(inverted) taken=first_multiple(dl-dr,r-l,bits).value_or(~U(0));
      else taken=l!=r?0:dl!=dr?1:~U(0);
    } else if(!dr)
      taken=rounds_in_order(inverted?Order::AboveOrEqual:Order::Below,test.op==Op::Slt,l,dl,r,bits);
    else if(!dl)
      taken=rounds_in_order(inverted?Order::BelowOrEqual:Order::Above,test.op==Op::Slt,r,dr,l,bits);
    else return decline(Reason::Moving);
    const unsigned skip=unsigned(std::min<U>(rounds-1,taken));
    if(skip<15) return decline(Reason::Short);
    // Reconstruct even transient outputs using the last skipped transition.
    // The next full iteration still executes architecturally, producing FLAGS.
    assign(skip-1);
    evaluate();
    for(const auto& a:law.assigns) if(a.place.space==Space::Register) {
      if(!ok[a.value]) return decline(Reason::Evaluation);
      work[a.place.index]=v[a.value];
    }
    fitted=highest;
    state=work;
    return skip+1;
  }
};
// Infer a stopping time from a graph with an invariant word, an advancing
// shift count, and a nonzero test. No code bytes, addresses or fixed registers.
// A grant always leaves a complete last round for architectural flags.
struct ShiftHorizon {
  using U=std::uint64_t;
  template<class Registers>
  static unsigned resolve(const Plan& plan,Registers& regs,unsigned grant) noexcept {
    if(grant<8 || regs.size()<16 || !plan.has_circuit() || !plan.can_run_ordered())return 0;
    const auto& l=plan.law();
    if(!l.stores.empty() || !l.loads.empty() || l.taken==kNone)return 0;
    const auto& g=l.graph;
    const auto constant=[&](Ref i,U value){
      return i!=kNone && g[i].op==Op::Const && g[i].imm==value;
    };
    const auto input=[&](Ref i){
      if(i==kNone || g[i].op!=Op::Input)return 16u;
      const auto p=Place::from_key(g[i].imm);
      return p.space==Space::Register && p.bits==64 && p.index<16 ? unsigned(p.index):16u;
    };
    const auto extract=[&](Ref i,unsigned bits){
      return i!=kNone && g[i].op==Op::Extract && !g[i].imm && g[i].bits==bits;
    };
    if(g[l.taken].op!=Op::Not)return 0;
    const auto& test=g[g[l.taken].a];
    if(test.op!=Op::Eq)return 0;
    const auto result=constant(test.b,0)?test.a:constant(test.a,0)?test.b:kNone;
    if(result==kNone || g[result].op!=Op::Shr)return 0;
    const auto& word=g[result];
    const unsigned width=word.bits;
    if(width!=64 && width!=32)return 0;
    const auto src=input(width==32 && extract(word.a,32)?g[word.a].a:word.a);
    if(src==16 || g[word.a].bits!=width)return 0;
    const auto& amount=g[word.b];
    if(amount.op!=Op::And || amount.bits!=8)return 0;
    const auto byte=constant(amount.b,width-1)?amount.a:constant(amount.a,width-1)?amount.b:kNone;
    if(!extract(byte,8))return 0;
    const auto increment=g[byte].a;
    const auto& sum=g[increment];
    if(sum.op!=Op::Add || (sum.bits!=32 && sum.bits!=64))return 0;
    const auto before=constant(sum.b,1)?sum.a:constant(sum.a,1)?sum.b:kNone;
    if(before==kNone || g[before].bits!=sum.bits)return 0;
    const auto counter=input(sum.bits==32 && extract(before,32)?g[before].a:before);
    if(counter==16 || counter==src)return 0;
    const auto represents=[&](Ref full,Ref part){
      return full==part || (g[full].op==Op::ZeroExtend && g[full].bits==64 && g[full].a==part);
    };
    bool update=false;
    unsigned out=16;
    for(const auto& a:l.assigns){
      if(a.place.space==Space::Flags)continue;
      const unsigned r=a.place.index;
      if(a.place.space!=Space::Register || a.place.bits!=64 || r>=16 || r==src)return 0;
      if(r==counter && represents(a.value,increment) && !update)update=true;
      else if(r!=counter && out==16 && represents(a.value,result))out=r;
      else return 0;
    }
    if(!update || out==16)return 0;
    const U x=regs[src]&low_mask(width);
    const unsigned first=unsigned((regs[counter]+1)&(width-1));
    if(!x)return 0;
    const unsigned length=64u-unsigned(__builtin_clzll(x));
    // x >> q is nonzero iff q is less than the bit length of x.
    // With the top bit set, all masked shifts succeed even at wrap.
    if(first>=length)return 0;
    unsigned skip=std::min(256u,grant)-1;
    if(length<width)skip=std::min(skip,length-first);
    if(skip<7)return 0;
    const auto last=(regs[counter]+skip)&low_mask(sum.bits);
    regs[out]=x>>(last&(width-1));
    regs[counter]=last;
    return skip+1;
  }
};
} // namespace mundo_x::laplace
