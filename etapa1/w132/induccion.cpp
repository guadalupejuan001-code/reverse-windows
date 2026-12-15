#include "mundo_x/laplace/induction.hpp"
#include <iostream>
#include <random>
#include <stdexcept>
using namespace mundo_x::laplace;
using U=std::uint64_t;
using State=std::array<U,16>;
static void check(bool v){if(!v)throw std::runtime_error("induction mismatch");}
int main(){
  std::mt19937_64 rnd(0x132);
  unsigned proved=0,rejected=0,nonlinear=0;
  U steps=0;
  Place x{Space::Register,0},s{Space::Register,1},y{Space::Register,2},limit{Space::Register,3};
  for(unsigned trial=0;trial<9000;trial++){
    Composer l;
    auto& g=l.graph();
    auto a=l.value(x),b=l.value(s),d=l.value(y),end=l.value(limit);
    const U stride=rnd()|1,scale=rnd()|1,offset=rnd();
    const unsigned mode=trial%6;
    auto next=g.binary(Op::Add,a,g.constant(stride,64));
    auto h=g.binary(Op::Add,g.binary(Op::Mul,a,g.constant(scale,64)),g.constant(offset,64));
    auto term=mode==0?h:g.binary(Op::Mul,h,h);
    if(mode==2) term=g.binary(Op::Mul,term,a);
    if(mode==4) term=g.binary(Op::Mul,term,term);
    if(mode==5) term=g.binary(Op::And,a,g.constant(0xffff,64));
    l.assign(x,next);
    l.assign(s,g.binary(Op::Add,b,term));
    if(mode==3) l.assign(y,g.binary(Op::Sub,d,b));
    l.branch(g.invert(g.compare(Op::Eq,next,end)));
    auto plan=Plan::compile(l.finish());
    State input{},state{};
    for(auto& v:input)v=rnd();
    const auto horizon=16+rnd()%345, grant=16+rnd()%340;
    input[3]=input[0]+stride*horizon; state=input;
    unsigned deg=0;
    const auto rounds=Induction::resolve(plan,state,grant,deg);
    if(mode>=4){check(!rounds && state==input);++rejected;continue;}
    check(rounds==std::min<U>(256,std::min(horizon,grant)));
    ++proved;nonlinear+=deg>1;
    for(unsigned i=1;i<rounds;i++){
      U f=input[0]*scale+offset;
      if(mode==3)input[2]-=input[1];
      input[1]+=mode==0?f:mode==2?f*f*input[0]:f*f;
      input[0]+=stride;
      check(input[0]!=input[3]);
      ++steps;
    }
    check(state==input);
  }
  // Four identical samples. The recurrence changes on the fifth update.
  Composer trap;
  auto& g=trap.graph();
  auto a=trap.value(x),b=trap.value(s);
  auto next=g.binary(Op::Add,a,g.constant(1,64));
  auto f=a;
  for(unsigned i=1;i<4;i++) f=g.binary(Op::Mul,f,g.binary(Op::Sub,a,g.constant(i,64)));
  trap.assign(x,next);trap.assign(s,g.binary(Op::Add,b,f));
  trap.branch(g.compare(Op::Ult,next,g.constant(100,64)));
  State state{};unsigned degree=0;
  check(!Induction::resolve(Plan::compile(trap.finish()),state,100,degree) && state==State{});
  std::cout<<"INDUCTION_PASS proved="<<proved<<" nonlinear="<<nonlinear<<" rejected="<<rejected
           <<" false_pattern_rejected=1 compared_rounds="<<steps<<std::endl;
}
