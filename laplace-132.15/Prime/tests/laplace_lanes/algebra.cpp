// Cross-check the actual plan against both the original scalar plan and an
// independent recurrence. No guest code, samples or saved results are inputs.
#include "mundo_x/laplace/plan.hpp"
#include <iostream>
#include <random>
#include <stdexcept>
using namespace mundo_x::laplace;
using U = std::uint64_t;
void ensure(bool ok){if(!ok)throw std::runtime_error("joint algebra invariant");}
Plan law(unsigned op, bool memory=false) {
  Composer c;
  auto& g=c.graph();
  const Place x{Space::Register,0}, count{Space::Register,1}, y{Space::Register,2}, k{Space::Register,3};
  auto a=c.value(x), b=c.value(y), d=c.value(k);
  if(memory)c.store(c.value(k),a,64);
  auto next=g.binary(op==0?Op::Sub:Op::Add,a,d);
  if(op==2)next=g.binary(Op::Add,next,a);
  if(op==3)next=g.binary(Op::Add,next,b);
  c.assign(x,next);
  c.assign(y,g.binary(Op::Add,b,next));
  auto n=g.binary(Op::Sub,c.value(count),g.constant(1,64));
  c.assign(count,n);
  c.branch(g.invert(g.compare(Op::Eq,n,g.constant(0,64))));
  c.work(5);
  return Plan::compile(c.finish());
}
int main() {
  std::mt19937_64 rnd(0xa55111);
  U checks=0,rounds=0,plans=0,collapsed=0;
  for(unsigned op=0;op<4;++op) {
    const auto plan=law(op);
    ensure(plan.resolvable());
    for(unsigned trial=0;trial<1024;++trial) {
      Plan::Wave wave{};
      const auto width=2+rnd()%15;
      const unsigned limit=64+rnd()%1024;
      for(auto& state:wave.states) {
        for(auto& r:state)r=rnd();
        state[1]=trial%3?64+rnd()%1200:0;
        if(trial%13==0)state[3]=~U(0);
      }
      auto before=wave.states;
      ensure(plan.resolve_lanes(wave,width,limit));
      ++plans;
      ensure(wave.mask==(1u<<width)-1 && wave.independent_squares>=wave.squares);
      collapsed+=wave.independent_squares-wave.squares;
      for(unsigned j=0;j<width;++j) {
        auto scalar=before[j];
        const auto n=plan.resolve([&](Place p,U& out){out=before[j][p.index];return true;},
            [&](Place p,U x){scalar[p.index]=x;},limit,4,nullptr,24);
        ensure(n && n==wave.rounds[j] && wave.states[j]==scalar);
        auto literal=before[j];
        ensure(n==std::min<U>(limit,literal[1]?literal[1]:~U(0)));
        for(unsigned i=1;i<n;++i) {
          auto x=literal[0],k=literal[3];
          literal[0]=op==0?x-k:op==1?x+k:op==2?2*x+k:x+literal[2]+k;
          literal[2]+=literal[0]; --literal[1];
        }
        ensure(literal==wave.states[j]); rounds+=n-1; ++checks;
      }
      for(unsigned j=width;j<16;++j)ensure(wave.states[j]==before[j]);
      auto failed=wave;
      failed.states[width-1][1]=1;
      auto unchanged=failed.states;
      ensure(!plan.resolve_lanes(failed,width,limit) && failed.states==unchanged &&
             failed.rounds==wave.rounds && failed.mask==wave.mask);
    }
  }
  Plan::Wave w{};
  ensure(!law(0,true).resolve_lanes(w,16,500));
  for(auto n:{0u,1u,17u})ensure(!law(0).resolve_lanes(w,n,500));
  // Dense maps at all supported dimensions. Different exponents in one
  // wave include 2^31, wraparound arithmetic and the final single round.
  U dense=0;
  for(unsigned n=1;n<=16;++n)for(unsigned trial=0;trial<24;++trial) {
    Affine a=Affine::identity(n);
    AffineLanes columns{};
    for(unsigned i=0;i<n;++i)for(unsigned k=0;k<n;++k)a.at(i,k)=rnd();
    for(unsigned j=0;j<16;++j) {
      columns.rounds[j]=j==0?1:j==1?0xffffffffu:j==2?0x80000001u:unsigned(rnd()|1);
      for(unsigned k=0;k<n;++k)columns.x[k][j]=rnd(),columns.delta[k][j]=rnd();
    }
    auto saved=columns;auto m=a;
    ensure(columns.project(m,16));
    for(unsigned j=0;j<16;++j) {
      std::array<U,16> x{},y{};
      for(unsigned k=0;k<n;++k)x[k]=saved.x[k][j],a.at(k,n)=saved.delta[k][j];
      a.power(saved.rounds[j]-1).apply(x.data(),y.data());
      for(unsigned k=0;k<n;++k)ensure(y[k]==columns.x[k][j]);
      ++dense;
    }
  }
  std::cout<<"LANES_ALGEBRA_PASS waves="<<plans<<" states="<<checks<<" literal_rounds="<<rounds
    <<" dense_states="<<dense<<" shared_squares_saved="<<collapsed<<"\n";
}
