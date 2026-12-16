// Offline arithmetic test only. The four pages are supplied separately by
// the owner. No symbol lookup, substitution, or host bridge is installed
// into a running Windows machine. Calls missing from the dump are explicit.
#include "laplace_crypto_probe.hpp"
#ifndef PRIOR
#include "mundo_x/laplace/ci_public_power.hpp"
#endif
#include <fstream>
#include <iostream>
#include <chrono>
#include <algorithm>
#include <vector>
#include <cstdint>
using namespace reverse_windows::laplace_probe;
using U=std::uint64_t;
using B=std::uint8_t;
using D=unsigned __int128;
using Data=std::vector<B>;
namespace {
constexpr U base=0x100000,mod=0x80000,input=0x81000,expArg=0x82000,answer=0x83000,work=0x84000,
            stack=0x9f008,finish=0x90000;
struct Sample {std::string id;unsigned pass,len;U inv;Data n,one,x,want,pad;};
struct Meter {U scalar=0,charged=0,fast=0,outer=0,squares=0,muls=0,red=0,windows=0,assists=0,power=0,tri=0,diag=0,parts=0,checkpoints=0;std::array<U,4> rows{};};
constexpr unsigned saved[]={Cpu::EBX,Cpu::EBP,Cpu::ESI,Cpu::EDI,Cpu::R12,Cpu::R13,Cpu::R14,Cpu::R15};
constexpr unsigned acc[]={Cpu::ESI,Cpu::EBP,Cpu::R10,Cpu::R11,Cpu::R12,Cpu::R13,Cpu::R14,Cpu::R15};
Data hex(const std::string& s) {
 require(!(s.size()&1),"odd hex length");
 Data a;
 for (size_t i=0;i<s.size();i+=2)a.push_back(B(std::stoul(s.substr(i,2),nullptr,16)));
 return a;
}
struct Runner {
 std::unique_ptr<PcMachine> m=guest();
 Cpu& c=m->cpu;
 Meter count{};
 bool fast,short_turns=false;
 U ticks=0;
 const Sample& s;
 unsigned g;
 U initial=0;
 explicit Runner(const Sample& fixture,bool speed):fast(speed),s(fixture),g(s.len/64) {
   require((g==4||g==6||g==8)&&s.len==g*64&&s.pass<=1&&
           s.n.size()==s.len&&s.one.size()==s.len&&s.x.size()==s.len&&
           s.want.size()==s.len&&s.pad.size()==s.len,"fixture length");
   for(auto file:{"18000","19000","25000","26000"}) {
     Data b(4096);
     std::ifstream f(std::string("pages/")+file+".bin",std::ios::binary);
     require(bool(f.read((char*)b.data(),4096)) && f.peek()==EOF,"missing page");
     write(base+std::stoul(file,nullptr,16),b);
   }
   c.memory.enable_code_page_versions(true);
   m->enable_boot_acceleration(speed);
   c.eflags=2;
   c.write32(mod,0);c.write32(mod+4,g); c.write32(mod+16,s.len);
   c.write64(mod+32,s.inv);write(mod+128,s.n);
   c.write32(expArg+32,65537);
   write(input,s.x);
   c.write64(base+0x2b290+24,base+0x18450);c.write64(base+0x2b290+32,base+0x18580);
   c.regs[Cpu::ECX]=mod;c.regs[Cpu::EDX]=input;c.regs[Cpu::R8]=expArg;c.regs[Cpu::R9]=answer;
   c.regs[Cpu::ESP]=stack;c.write64(stack,finish);c.write64(stack+40,work);c.write64(stack+48,4096);
   c.eip=base+0x19500;
   initial=c.instructions;
 }
 Data read(U a,unsigned len) {Data b(len);c.memory.read_block(a,b.data(),len);return b;}
 void write(U a,const Data& v) {c.memory.write_block(a,v.data(),v.size());}
 void check(bool cond,const char* note) {
   if(!cond) {
     std::cerr<<s.id<<" fast="<<fast<<" rva="<<std::hex<<c.eip-base<<" rsp="<<c.regs[Cpu::ESP]
              <<" cr2="<<c.cr2<<std::dec<<" retired="<<c.instructions-initial<<"\n";
     throw std::runtime_error(note);
   }
 }
 void run(unsigned steps) {
   const auto before=c.instructions;
   if (fast && short_turns) {
     const auto t=ticks;
     while(c.instructions-before<steps) {
       const auto at=c.instructions;
       const auto budget=std::min<unsigned>(32,steps-unsigned(at-before));
       m->run(budget);
       check(c.instructions>at&&c.instructions-at<=budget,"invalid short turn");
     }
     check(ticks-t==steps,"peripheral time drift");
   } else if (fast) m->run(steps);
   else for(unsigned i=0;i<steps;++i)check(c.step()==StepResult::Executed,"guest step");
   check(!c.fault&&!c.halted&&c.instructions-before==steps,"lost or excess work");
 }
 void leave() {
   auto& sp=c.regs[Cpu::ESP]; c.eip=c.read64(sp);sp+=8; ++count.assists;
 }
 // The snapshots cover the complete inner Montgomery product of each
 // 512-bit window, ending before the first truncated instruction. The
 // uncaptured carry and conditional final subtraction are host arithmetic.
 void reduce() {
   const auto ptr=c.regs[Cpu::EDX],out=c.regs[Cpu::R8],sp=c.regs[Cpu::ESP];
   check(c.regs[Cpu::ECX]==mod && ptr==work+2*s.len,"reduction arguments");
   U keep[8];for(unsigned j=0;j<8;++j)keep[j]=c.regs[saved[j]];
   const auto mlen=s.len/8;
   unsigned top=0;
   for(unsigned k=0;k<g;++k){
     if(k){c.eip=base+0x2653b;c.regs[Cpu::ECX]=mod;c.regs[Cpu::R8]=ptr+k*64;}
     run((k?0:16)+248+236*(g-1)+1);
     check(c.eip==base+0x26ffe && c.regs[Cpu::ESP]==sp-64,"reduction boundary");
     const U high=ptr+s.len+64*k;
     U carry=0;
     for(unsigned j=0;j<8;++j) {
       const D v=D(c.read64(high+8*j))+c.regs[acc[j]]+carry;
       c.write64(high+8*j,U(v));carry=U(v>>64);
     }
     for(unsigned j=k*8+8;carry&&j<mlen;++j) {
       const U p=ptr+s.len+8*j;const U v=c.read64(p)+1;c.write64(p,v);carry=v==0;
     }
     top+=unsigned(carry);
     ++count.windows;
   }
   check(top<=1,"high carry");
   U borrow=0;std::array<U,64> sub{};
   for(unsigned j=0;j<mlen;++j) {
     const D v=D(c.read64(ptr+s.len+8*j))-c.read64(mod+128+8*j)-borrow;
     sub[j]=U(v);borrow=U(v>>127);
   }
   for(unsigned j=0;j<mlen;++j)c.write64(out+8*j,top||!borrow?sub[j]:c.read64(ptr+s.len+8*j));
   for(unsigned j=0;j<8;++j)c.regs[saved[j]]=keep[j];
   c.regs[Cpu::ESP]=sp;
   ++count.red; leave();
 }
 // Decode the final Montgomery representation only for the independent
 // comparison. This never supplies data to a running guest verification.
 Data decode() {
   const unsigned l=s.len/8;
   std::array<U,130> tmp{};
   for (unsigned j=0;j<l;++j)tmp[j]=c.read64(answer+8*j);
   for (unsigned i=0;i<l;++i) {
     const U q=tmp[i]*s.inv;U cy=0;
     for(unsigned j=0;j<l;++j) {
        const D t=D(q)*c.read64(mod+128+8*j)+tmp[i+j]+cy;
        tmp[i+j]=U(t);cy=U(t>>64);
     }
     for(unsigned j=i+l;cy;++j){const D t=D(tmp[j])+cy;tmp[j]=U(t);cy=U(t>>64);}
     check(tmp[i]==0,"bad Montgomery inverse");
   }
   Data v(s.len);std::memcpy(v.data(),tmp.data()+l,v.size());return v;
 }
 void power(bool compare_plan=false) {
#ifndef PRIOR
   using Director=mundo_x::laplace::CiPower65537;
   Director::Chain plan;
   bool ready=false;
#endif
   if(short_turns) {
     m->device_step_hook=[this]{++ticks;};
     m->device_batch_limit_hook=[](unsigned n){return n;};
     m->device_batch_advance_hook=[this](unsigned n){ticks+=n;};
   }
   U keep[8];for(unsigned i=0;i<8;++i)keep[i]=c.regs[saved[i]];
   while(c.eip!=finish){
     const auto off=c.eip-base;
     check(c.instructions-initial<2000000,"timeout");
#ifndef PRIOR
     if(compare_plan && off==0x195f8) {
       auto value=[&](U a) {
         Director::Value z{};
         for(unsigned i=0;i<s.len/8;++i)z[i]=c.read64(a+i*8);
         return z;
       };
       const auto p=c.regs[Cpu::EBX];
       check(!ready&&c.read32(p+4)==g&&c.read32(p+16)==s.len,"modulus metadata");
       ready=Director::compute(s.len/8,c.regs[Cpu::EBP],c.read64(p+32),value(p+128),
                              value(c.regs[Cpu::R15]),value(c.regs[Cpu::R14]),plan);
       check(ready,"public chain");
     }
     if(compare_plan && (off==0x19627||off==0x19647||off==0x1967f)) {
       unsigned i=count.checkpoints;
       check(ready&&i<18&&off==U(i==0?0x19627:i==17?0x1967f:0x19647),"wrong order");
       const U p=c.regs[i==0?Cpu::R15:i==17?Cpu::R12:Cpu::R14];
       for(unsigned j=0;j<s.len/8;++j)check(plan[i][j]==c.read64(p+8*j),"intermediate residue");
       ++count.checkpoints;
     }
#endif
     if(off==0x11080) {
        check(c.regs[Cpu::ECX]==1&&c.regs[Cpu::EDX]==mod&&c.regs[Cpu::R8]==work,"Montgomery one");
        write(work,s.one);leave();
     } else if(off==0x2abc0){
        check(c.regs[Cpu::EDX]==input&&c.regs[Cpu::ECX]==work+s.len&&c.regs[Cpu::R8]==s.len,"copy");
        write(work+s.len,read(input,s.len));leave();
     } else if(off==0x25450){
        run(16+7*g+g*(8+236*g+18)+9);
        check(c.eip==base+0x18480,"raw product return");++count.muls;
     } else if(off==0x25a80){
        run(16+11*g+g*117+18*(g-1)+236*(g*(g-1)/2)+13+88*g+9);
        check(c.eip==base+0x185a9,"raw square return");++count.squares;
     } else if(off==0x26510) reduce();
     else {
       check((off>=0x19500&&off<0x196a0)||(off>=0x18450&&off<0x1849e)||
             (off>=0x18580&&off<0x185c7),"outside captured code");
       ++count.outer;
       check(c.step()==StepResult::Executed,"outer function");
     }
   }
   check(c.regs[Cpu::ESP]==stack+8,"unbalanced stack");
   for(unsigned i=0;i<8;++i)check(keep[i]==c.regs[saved[i]],"nonvolatile register");
   check(count.muls==2&&count.squares==16&&count.red==18&&count.assists==20,"wrong chain");
   count.charged=c.instructions-initial;
   count.fast=c.mulx_adx_chain_batches()*20;
#ifndef PRIOR
   const auto& z=c.ci_mulsub32_stats();
   count.power=z.power_steps();count.rows=z.power_rows;count.tri=z.triangles;count.diag=z.diagonals;count.parts=z.square_part_steps;
   check(count.power+count.fast<=count.charged,"duplicate step credit");
   check(!compare_plan||count.checkpoints==18,"missing result");
#endif
   auto plain=decode();
   check(plain==s.want,"power differs from Python");
   check(std::equal(plain.rbegin(),plain.rend(),s.pad.begin())==bool(s.pass),"PKCS1 digest differs");
 }
 void compare(Runner& r) {
   c.materialize_ether_flags();r.c.materialize_ether_flags();
   check(count.charged==r.count.charged && c.regs==r.c.regs && c.eflags==r.c.eflags &&
        c.eip==r.c.eip&&c.last_decoded_bytes()==r.c.last_decoded_bytes(),"architecture");
   check(read(mod,0x5000)==r.read(mod,0x5000)&&read(stack-2048,4096)==r.read(stack-2048,4096),"guest RAM");
 }
};
} // namespace
int main(int argc,char**argv) {
 try {
  std::string id,inv,n,one,x,want,pad;unsigned pass,len,total=0;
  const bool timed_slices=argc==2&&std::string(argv[1])=="--bench-slices";
  const bool bench=timed_slices||(argc==2&&std::string(argv[1])=="--bench");
  const bool slices=timed_slices||(argc==2&&std::string(argv[1])=="--slices");
  require(bench||slices||argc==1,"mode");
  std::cout<<"id,pass,bits,steps,outer,mul,square,red,windows,host_returns,old_steps,power_steps,product_rows,square_rows,elimination_rows,reduction_rows,triangles,diagonals,partial_steps,checks,ns\n";
  while(std::cin>>id) {
   require(bool(std::cin>>pass>>len>>inv>>n>>one>>x>>want>>pad),"truncated fixture");
   Sample s{id,pass,len,std::stoull(inv,nullptr,16),hex(n),hex(one),hex(x),hex(want),hex(pad)};
   Runner b(s,true);b.short_turns=slices;
   U ns=0;
   if(!bench) { Runner a(s,false);a.power();b.power(true);a.compare(b); }
   else {
     const auto begin=std::chrono::steady_clock::now();
     b.power();
     ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();
   }
   const auto& t=b.count;
   std::cout<<s.id<<','<<s.pass<<','<<8*len<<','<<t.charged<<','<<t.outer<<','<<t.muls<<','
      <<t.squares<<','<<t.red<<','<<t.windows<<','<<t.assists<<','<<t.fast<<','<<t.power;
   for(auto v:t.rows)std::cout<<','<<v;
   std::cout<<','<<t.tri<<','<<t.diag<<','<<t.parts<<','<<t.checkpoints<<','<<ns<<std::endl;
   ++total;
  }
  require(total!=0&&std::cin.eof(),"missing data");
  std::cerr<<"CI_POWER_REPLAY_PASS cases="<<total<<" differences=0\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
