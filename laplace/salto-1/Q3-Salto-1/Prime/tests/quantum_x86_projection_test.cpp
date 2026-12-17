#include "pc_machine.hpp"
#include <random>
#include <iostream>
#include <array>
#include <stdexcept>
#include <vector>
namespace e=cosmic_pc::ether_arm64;
using Word=std::uint64_t;
using Bytes=std::vector<std::uint8_t>;
using Regs=std::array<Word,16>;
void require(bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);}
int main() try {
  std::mt19937_64 rng(0x73'045'010);
  constexpr unsigned regs[]={0,2,3,5,6,7};
  unsigned accepted=0,declined=0;
  Word instructions=0;
  for(unsigned i=0;i<4096;++i) {
    bool wide=i&1,ctrl=i&2;
    const unsigned bits=wide?64:32;
    const Word mask=wide?UINT64_MAX:UINT32_MAX;
    Regs start;
    for(auto& x:start)x=rng();
    const unsigned len=1+rng()%9, limit=1+rng()%1024, count=1+rng()%1201;
    start[1]=(ctrl?0:(rng()&~Word(UINT32_MAX)))|count;
    Bytes code;
    struct Action {unsigned d,s,k,r; Word imm;};
    std::vector<Action> ops;
    for(unsigned j=0;j<len;++j){
      unsigned d=regs[rng()%6],s=regs[rng()%6];
      if(s==d)s=regs[(std::find(regs,regs+6,d)-regs+1)%6];
      auto type=unsigned(rng()%4),rot=unsigned(1+rng()%(bits-1));
      const auto imm=std::uint8_t(rng());
      if(wide)code.push_back(0x48);
      if(type==0)code.insert(code.end(),{0x31,std::uint8_t(192+8*s+d)});
      if(type==1)code.insert(code.end(),{0x83,std::uint8_t(240+d),imm});
      if(type>=2)code.insert(code.end(),{0xc1,std::uint8_t(192+(type-2)*8+d),std::uint8_t(rot)});
      ops.push_back({d,s,type,type==3?bits-rot:rot,Word(std::int8_t(imm))});
    }
    if(ctrl)code.push_back(0x48);
    if(i&4)code.insert(code.end(),{0xff,0xc9});
    else code.insert(code.end(),{0x83,0xe9,0x01});
    code.push_back(0x75);code.push_back(std::uint8_t(-int(code.size())-1));
    const auto b=e::decode(code.data(),code.size(),0x20000,true);
    e::ReversibleLoop solver;
    require(b.size==code.size() && solver.compile(b),"valid form declined");
    auto actual=start,expected=start;
    const auto n=solver.project(start.data(),limit,actual);
    const auto horizon=std::min(limit,count);
    if(horizon<8) {require(!n && actual==start,"short projection changed state");++declined;continue;}
    require(n==horizon,"wrong exit");
    for(unsigned t=1;t<n;++t) {
      for(auto op:ops) {
        auto& x=expected[op.d];
        x&=mask;
        if(op.k==0)x^=expected[op.s];
        else if(op.k==1)x^=op.imm;
        else x=(x<<op.r)|(x>>(bits-op.r));
        x&=mask;
      }
      expected[1]=(expected[1]-1)&(ctrl?UINT64_MAX:Word(UINT32_MAX));
    }
    require(actual==expected,"projection mismatch");
    const auto exit=solver.expected_exit(actual);
    const unsigned outcome=(count==n?1u:2u);
    auto final=actual;
    final[1]=(final[1]-1)&(ctrl?UINT64_MAX:Word(UINT32_MAX));
    require(exit.agrees(final,outcome) && !exit.agrees(final,3-outcome) &&
            !exit.agrees(final,0),"native branch validation");
    final[1]^=1;
    require(!exit.agrees(final,outcome),"native counter validation");
    ++accepted;
    instructions+=Word(n-1)*b.count;
    for(unsigned invalid=0;invalid<7;++invalid) {
      auto bad=b;
      switch(invalid) {
        case 0:bad.instructions[0].lhs.reg=1;break;
        case 1:bad.instructions[0].rhs.memory=true;break;
        case 2:bad.instructions[0].kind=e::Instruction::Add;break;
        case 3:bad.instructions[0].width=2;break;
        case 4:bad.instructions[b.count-1].opcode=0x74;break;
        case 5:bad.instructions[0].rhs.immediate=false;bad.instructions[0].rhs.reg=bad.instructions[0].lhs.reg;break;
        case 6:bad.writes=1;break;
      }
      actual=start;
      require(!solver.compile(bad) && !solver.project(start.data(),limit,actual) && actual==start,"unsafe form accepted");
    }
  }
  std::cout<<"QUANTUM_PROJECTION_PASS programs=4096 accepted="<<accepted<<" short="<<declined
           <<" arm_tail_guards="<<4*accepted<<" negative="<<accepted*7<<" projected_steps="<<instructions<<" differences=0\n";
} catch(const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
