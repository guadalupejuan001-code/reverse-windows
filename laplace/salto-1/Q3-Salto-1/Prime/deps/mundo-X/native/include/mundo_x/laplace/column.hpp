#pragma once
#include "mundo_x/laplace/plan.hpp"
namespace mundo_x::laplace {
// Lift the low and high halves of a shared expression to a wide integer.
// For B=2^32, B*c[n+1]+y[n] = a*x[n]+b*z[n]+c[n]+d implies
// Y + B^N*c[N] = a*X + b*Z + c[0] + d*(B^N-1)/(B-1).
// The graph, not guest code addresses or register choices, supplies the
// coefficients. Unsigned overflow in a 64-bit intermediate is allowed only
// when the resulting expression still fits at the split.
struct Column {
  using U=std::uint64_t;
  using Wide=__uint128_t;
  static constexpr U mask=0xffffffff;
  unsigned ptr=16,counter=16,carry=16,inputs=0;
  U to=0,from[2]{},coef[2]{},bias=0,keep[2]={~U(0),~U(0)};
  unsigned uses[2]{};
  bool identity(U incoming) const noexcept {
    if(incoming || bias)return false;
    U scale=0;
    for(unsigned j=0;j<inputs;++j) {
      if(!coef[j] || !keep[j])continue;
      if(from[j]!=to || keep[j]!=~U(0))return false;
      scale+=coef[j];
    }
    return scale==1;
  }
  struct Form {
    U x=0,z=0,c=0,k=0;
    bool scalar() const {return !x && !z && !c;}
    void add(const Form& q,U f){x+=q.x*f;z+=q.z*f;c+=q.c*f;k+=q.k*f;}
  };
  template<class State>
  bool infer(const Plan& p,const State& r) noexcept {
    const auto& l=p.law();
    if(!p.has_circuit() || !p.can_run_ordered() || l.stores.size()!=1 || l.loads.empty() || l.loads.size()>2) return false;
    const auto& g=l.graph;
    const auto& store=l.stores[0];
    const auto& low=g[store.value];
    if(store.bits!=32 || low.op!=Op::Extract || low.imm || g[low.a].bits!=64) return false;
    const auto input=[&](Ref i){
      if(i==kNone || g[i].op!=Op::Input)return 16u;
      auto q=Place::from_key(g[i].imm);
      return q.space==Space::Register && q.bits==64 && q.index<16?unsigned(q.index):16u;
    };
    auto constant=[&](Ref i,U k){return i!=kNone && g[i].op==Op::Const && g[i].imm==k;};
    ptr=input(store.address);
    if(ptr>=16)return false;
    unsigned changed=0,used=0;
    std::array<bool,Plan::kMaxNodes> live{};
    live[l.taken]=live[store.value]=live[store.address]=true;
    for(auto i:l.loads)live[i]=true;
    for(auto a:l.assigns)if(a.place.space==Space::Register)live[a.value]=true;
    for(Ref i=Ref(g.size());i-- > 0;)if(live[i]) {
      if(input(i)<16)used|=1u<<input(i);
      for(auto j:{g[i].a,g[i].b,g[i].c})if(j!=kNone)live[j]=true;
    }
    for(const auto& a:l.assigns)if(a.place.space==Space::Register) {
      const auto i=a.place.index;
      changed|=1u<<i;
      const auto& v=g[a.value];
      if(v.op==Op::Shr && v.a==low.a && constant(v.b,32))carry=i;
      else if(v.op==Op::Add && input(v.a)==i && constant(v.b,~U(0)))counter=i;
      else if(i==ptr && v.op==Op::Add && input(v.a)==i && constant(v.b,4)){}
      else if(used>>i&1)return false;
    }
    if(carry>=16 || counter>=16 || ptr==carry || counter==ptr || counter==carry || !(changed>>ptr&1) ||
       (changed&used&~((1u<<ptr)|(1u<<counter)|(1u<<carry))))return false;
    if(g[l.taken].op!=Op::Not)return false;
    const auto& test=g[g[l.taken].a];
    if(test.op!=Op::Eq)return false;
    const auto ends=[&](Ref i,Ref j){
      if(input(i)==counter && constant(j,1))return true;
      return g[i].op==Op::Add && input(g[i].a)==counter && constant(g[i].b,~U(0)) && constant(j,0);
    };
    if(!ends(test.a,test.b) && !ends(test.b,test.a))return false;
    // Fold invariant subgraphs used for base addresses and masks.
    std::array<U,Plan::kMaxNodes> value;
    std::array<bool,Plan::kMaxNodes> known;
    g.evaluate([&](Place p,U& v){
      if(p.space!=Space::Register || p.index>=16 || (changed>>p.index&1))return false;
      v=r[p.index];return true;
    },[](U,unsigned,unsigned,U&){return false;},value.data(),known.data());
    to=r[ptr];inputs=unsigned(l.loads.size());
    for(unsigned i=0;i<inputs;++i) {
      const auto& load=g[l.loads[i]];
      if(load.bits!=32 || load.imm)return false;
      const auto& addr=g[load.a];
      if(load.a==store.address)from[i]=to;
      else if(addr.op==Op::Add && (addr.a==store.address || addr.b==store.address)) {
        const auto j=addr.a==store.address?addr.b:addr.a;
        if(known[j])from[i]=to+value[j];
        else return false;
      } else return false;
    }
    // Symbolic linearization in the independent words and the incoming carry.
    unsigned visits=0;
    const auto prove=[&](auto&& self,Ref i,Form& out)->bool {
      if(++visits>128 || i==kNone)return false;
      const auto& n=g[i];
      if(known[i]){out.k=value[i];return true;}
      if(input(i)==carry && r[carry]<=mask){out.c=1;return true;}
      auto source=i;
      U filter=mask;
      if(n.op==Op::And && (known[n.a] || known[n.b])) {
        source=known[n.a]?n.b:n.a;
        filter&=known[n.a]?value[n.a]:value[n.b];
        if(g[source].op==Op::ZeroExtend)source=g[source].a;
      }
      for(unsigned j=0;j<inputs;j++)if(source==l.loads[j]) {
        const auto bits=filter*0x100000001ULL;
        if(uses[j]++ && keep[j]!=bits)return false;
        keep[j]=bits;
        (j?out.z:out.x)=1;
        return true;
      }
      if(n.op==Op::Extract && n.imm==0 && n.bits==32 && input(n.a)==carry){out.c=1;return true;}
      if(n.bits!=64)return false;
      if(n.op==Op::ZeroExtend)return self(self,n.a,out);
      if(n.op!=Op::Add && n.op!=Op::Mul && n.op!=Op::Sub)return false;
      Form a,b;
      if(!self(self,n.a,a) || !self(self,n.b,b))return false;
      if(n.op!=Op::Mul){out=a;out.add(b,n.op==Op::Add?1:~U(0));return true;}
      if(a.scalar())out.add(b,a.k);
      else if(b.scalar())out.add(a,b.k);
      else return false;
      return true;
    };
    Form f;
    if(!prove(prove,low.a,f) || f.c!=1 || (Wide(f.x)+f.z+1)*mask+f.k>~U(0) || f.k>mask)return false;
    coef[0]=f.x;coef[1]=f.z;bias=f.k;
    return true;
  }
  // No arithmetic is performed per guest instruction. Combine two digits
  // per host product. Dense inputs still count as traversed in the ledger.
  U combine(const U* x,const U* z,U* y,unsigned pairs,U c) const noexcept {
    for(unsigned j=0;j<pairs;j++) {
      auto a=Wide(x[j]&keep[0])*coef[0]+c+Wide(bias)*0x100000001ULL;
      if(inputs==2)a+=Wide(z[j]&keep[1])*coef[1];
      y[j]=U(a);c=U(a>>64);
    }
    return c;
  }
};
}
