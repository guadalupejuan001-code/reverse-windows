// Differential tests at every possible row start, including partial grants.
#include "laplace_crypto_probe.hpp"
#include <fstream>
#include <iostream>
#include <random>
#include <vector>
#include <iomanip>
using namespace reverse_windows::laplace_probe;
using U=std::uint64_t;
using B=std::uint8_t;
namespace cp=cosmic_pc::ci_power;
constexpr U code=0x120000,a=0x80040,b=0x81080,d=0x820c0;
void load(PcMachine& m){
 for(auto f:{"25000","26000"}){
   std::array<B,4096> page;
   std::ifstream in(std::string("pages/")+f+".bin",std::ios::binary);
   require(bool(in.read((char*)page.data(),page.size())),"missing page");
   m.cpu.memory.write_block(0x100000+std::stoul(f,nullptr,16),page.data(),page.size());
 }
 m.cpu.memory.enable_code_page_versions(true);
 m.enable_boot_acceleration(true);
}
void setup(Cpu& c,unsigned k,unsigned j,unsigned i,U seed){
 std::mt19937_64 rng(seed);
 c.materialize_ether_flags();
 auto next=[&]()->U{return i==0?~U(0):i==1?0:rng();};
 for(auto& z:c.regs) z=next();
 c.eip=code+(k==4?cp::tri_ip[j]:k==5?cp::diag_ip[j]:cp::off[k][j]);
 c.eflags=2|(rng()&0xcd5U &~0x100U);
 c.regs[Cpu::ECX]=a;
 c.regs[Cpu::R8]=k==0?b:d;
 c.regs[Cpu::EDI]=k==0?d:k>=4?next():b;
 for(U p:{a,b,d})for(unsigned h=0;h<20;++h)c.write64(p-16+8*h,next());
 const U x=c.read64(a)|1;c.write64(a,x);
 if(k==2){U t=1;for(unsigned l=0;l<6;++l)t*=2-x*t;c.regs[Cpu::EDI]=-t;}
}
std::array<U,60> snapshot(Cpu& c){
 std::array<U,60> z;int t=0;
 for(U p:{a,b,d})for(unsigned h=0;h<20;++h)z[t++]=c.read64(p-16+8*h);
 return z;
}
int main(){
 try{
  auto m=guest(),ref=guest();load(*m);load(*ref);
  auto& c=m->cpu;auto& r=ref->cpu;
  std::mt19937_64 gen(0x1321401);
  U fields=0,denied=0,admit=0,steps=0,shorts=0;
  for(unsigned k=0;k<6;++k)for(unsigned j=0;j<(k<4?8:4);++j)for(unsigned i=0;i<96;++i){
   const U seed=gen();
   setup(c,k,j,i,seed);setup(r,k,j,i,seed);
   unsigned unit=k==4?cp::tri_cost[j]:k==5?cp::diag_cost[j]:29,cap=k<4?8-j:1;
   unsigned budget=i<2?232:i==2?unit-1:i==3?unit:i==4?0:i==5?unit+1:gen()%257;
   unsigned want=unit*std::min(cap,budget/unit);
   if(!j&&((k==4&&budget>=115)||(k==5&&budget>=82)))want=k==4?115:82;
   auto before=c.instructions,orig=c.ci_mulsub32_stats().power_steps();
   unsigned n=c.try_ci_dispatch(budget);
   if(n!=want){std::cerr<<"k="<<k<<" j="<<j<<" i="<<i<<" budget="<<budget<<" n="<<n<<" want="<<want<<'\n';throw std::runtime_error("grant");}
   require(c.instructions==before+n&&c.ci_mulsub32_stats().power_steps()==orig+n,"credit");
   for(unsigned t=0;t<n;++t)require(r.step()==StepResult::Executed&&!r.fault,"reference");
   c.materialize_ether_flags();r.materialize_ether_flags();
   if(c.regs!=r.regs || c.eflags!=r.eflags || c.eip!=r.eip ||
      (n&&c.last_decoded_bytes()!=r.last_decoded_bytes()) || snapshot(c)!=snapshot(r)){
     std::cerr<<"k="<<k<<" j="<<j<<" i="<<i<<" n="<<n<<std::hex<<" flags="<<c.eflags<<"/"<<r.eflags<<" ip="<<c.eip<<"/"<<r.eip<<'\n';
     for(unsigned h=0;h<c.regs.size();++h)if(c.regs[h]!=r.regs[h])std::cerr<<h<<" "<<c.regs[h]<<" != "<<r.regs[h]<<'\n';
     throw std::runtime_error("architecture");
   }
   n?++admit:++shorts;steps+=n;++fields;
  }
  auto reject=[&](const char* name){
    auto state=snapshot(c);auto regs=c.regs;auto flags=c.eflags;
    U ip=c.eip,old=c.instructions;
    require(!c.try_ci_dispatch(232)&&c.eip==ip&&c.regs==regs&&c.eflags==flags&&
            !c.fault&&c.instructions==old&&snapshot(c)==state,name);++denied;
  };
  for(unsigned k=0;k<6;++k){
   auto init=[&]{setup(c,k,0,10,gen());};
   init();c.eflags|=0x100;reject("single step");
   init();c.eflags|=0x10000;reject("resume");
   init();c.step_trace_hook=[](const auto&){};reject("trace");c.step_trace_hook={};
   init();c.enable_ci_mulsub32_hook(false);reject("disabled");c.enable_ci_mulsub32_hook(true);
   init();c.regs[Cpu::ECX]=d;reject("alias");
   init();c.regs[Cpu::ECX]=0x80ff0;reject("split read");
   init();c.regs[Cpu::ECX]=0x800000000000ULL;reject("unmapped");
   init();c.regs[k?Cpu::R8:Cpu::EDI]=0x82fe0;reject("split write");
   init();c.regs[k?Cpu::R8:Cpu::EDI]=c.eip&~U(4095);reject("code destination");
   if(k==2){init();++c.regs[Cpu::EDI];reject("inverse");}
   for(unsigned q=0;q<(k==1?2:1);++q) {
      init();if(k==1&&q)c.eip=code+cp::off[1][3];
      U p=(c.eip&~U(4095))+q*4096+17;
      B prev=c.read8(p);c.write8(p,prev^1);reject("stale code");require(!c.ci_power_short_turn(1),"stale yield");c.write8(p,prev);
      require(c.ci_power_short_turn(1),"missing yield");
      require(c.try_ci_dispatch(232)>0,"restored code");
   }
  }
  require(c.ci_mulsub32_stats().power_steps()>0,"not reached");
  std::cout<<"CI_GUARDS_PASS starts=40 tests="<<fields<<" admitted="<<admit
           <<" short="<<shorts<<" steps="<<steps<<" extra_rejects="<<denied<<" disagreements=0\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
