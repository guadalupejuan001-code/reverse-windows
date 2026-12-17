#include <mundo_x/laplace/bit_induction.hpp>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace mundo_x::laplace;
using U=std::uint64_t;
using Registers=std::array<U,16>;
static void check(bool b,const char* what){if(!b)throw std::runtime_error(what);}
int main() {
 try{
  std::mt19937_64 rng(0x1321203);unsigned answers=0,declines=0,bad=0;U skipped=0;
  for(unsigned t=0;t<24000;++t) {
    unsigned w=t%2?64:32;U mask=low_mask(w);
    Registers s{};
    for(auto& x:s)x=rng();
    const U step=(rng()%19)+1;
    const unsigned length=1+rng()%302,grant=1+rng()%300;
    const unsigned mode=t/2%10;
    if(mode==1||mode==2)s[0]=(mode==1?1000:U(-1000));
    const U end=(s[0]+step*length)&mask;
    s[5]=end;
    Composer c;auto& g=c.graph();
    auto reg=[&](unsigned i){auto x=c.value({Space::Register,std::uint16_t(i),64});
      return w==64?x:g.extract(x,0,32);};
    auto put=[&](unsigned i,Ref x){c.assign({Space::Register,std::uint16_t(i),64},
        w==64?x:g.extend(Op::ZeroExtend,x,64));};
    auto x=reg(0),a=reg(1),b=reg(2),h=reg(3),q=reg(4),limit=reg(5);
    auto next=g.binary(Op::Add,x,g.constant(step,w));
    auto data=g.binary(Op::Or,g.binary(Op::And,g.binary(Op::Xor,a,b),h),q);
    // Cross-bit and cross-register feedback must never pass as pointwise.
    if(mode==8)data=g.binary(Op::Shr,data,g.constant(1,8));
    if(mode==9)data=g.binary(Op::Xor,data,x);
    put(0,next);put(1,data);put(6,g.binary(Op::Add,data,x));
    auto taken=mode==1?g.compare(Op::Ult,next,limit):mode==2?g.compare(Op::Slt,next,limit):
       g.invert(g.compare(Op::Eq,next,limit));
    c.branch(taken);
    auto plan=Plan::compile(c.finish());
    auto result=s;
    auto rounds=BitInduction::resolve(plan,result,grant);
    if(mode>=8){check(!rounds && result==s,"invalid bit proof");++bad;continue;}
    const auto expected=std::min<unsigned>({length,grant,256});
    if(expected<16){check(!rounds&&result==s,"short interval");++declines;continue;}
    check(rounds==expected,"incorrect horizon");
    for(unsigned i=1;i<rounds;++i){
      s[1]=(((s[1]^s[2])&s[3])|s[4])&mask;
      s[6]=(s[1]+s[0])&mask;
      s[0]=(s[0]+step)&mask;
      check(s[0]!=end,"skipped an exit");
    }
    check(result==s,"different projected registers");++answers;skipped+=rounds-1;
  }
  std::cout<<"BIT_INDUCTION_PASS inputs=24000 accepted="<<answers<<" short="<<declines
           <<" unsafe_rejected="<<bad<<" compared_rounds="<<skipped<<" differences=0\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
