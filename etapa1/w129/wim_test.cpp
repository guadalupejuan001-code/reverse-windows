// Two artificial Win64 callers and a return stub in a throwaway CPU build.
// Expected bytes come directly from the literal pattern, not the decoder.
#include "pc_machine.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace cosmic_pc;
using U=std::uint64_t;
using B=std::uint8_t;
using Buf=std::vector<B>;
static unsigned checks=0;
static void check(bool good,const char* why) {
  ++checks;
  if(!good)throw std::runtime_error(why);
}
static Buf encode(const Buf& pattern) {
  // A WIM LZX verbatim block. Two one-bit literal codes, no matches.
  Buf data;unsigned bits=0,word=0;
  auto write=[&](unsigned v,unsigned n) {
    while(n) {
      word=(word<<1)|((v>>--n)&1);
      if(++bits==16) {
        data.push_back(B(word));data.push_back(B(word>>8));
        word=bits=0;
      }
    }
  };
  if(pattern.size()==32768)write(3,4);
  else { write(2,4);write(unsigned(pattern.size()),16); }
  for(unsigned count:{256U,240U,249U}) {
    for(unsigned i=0;i<20;++i)write(i==0 || i==16,4);
    for(unsigned i=0;i<count;++i)write(i<2 && count!=240,1);
  }
  for(auto b:pattern)write(b,1);
  if(bits)write(0,16-bits);
  return data;
}

int main(int argc,char** argv) {
  check(argc==2,"fixture");
  std::ifstream stream(argv[1],std::ios::binary);
  const Buf fixture{std::istreambuf_iterator<char>(stream),{}};
  check(fixture.size()==1152,"guest");
  PcMachine pc(32U<<20);
  auto& c=pc.cpu;
  pc.boot_long_mode_demo();
  for(unsigned i=0;i<5000 && !c.is_long_mode();++i)check(c.step()!=StepResult::Faulted,"boot");
  check(c.is_long_mode() && c.cpl()==0,"long64");
  c.write64(0x1000,0x2003);c.write64(0x2000,0x3003);
  for(unsigned i=0;i<8;++i)c.write64(0x3000+8*i,0x83+(U(i)<<21));
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  Cpu::set_laplace_director_level(2);
  c.enable_laplace_codecs(true);
  constexpr U target=0x41000,sp=0x78ff8,src=0x8efe0,dst=0x5f8050,ctx=0x50000,ref=0x321070;
  constexpr unsigned chunk=32768;
  Buf pattern(chunk),zero(chunk,0xeb),actual(chunk);
  for(unsigned i=0;i<chunk;++i)pattern[i]=B(((i*731U)^(i>>4))&1);
  auto packed=encode(pattern);
  check(laplace_codecs::lzx_wim_decode(packed.data(),packed.size(),actual.data(),chunk)
        && actual==pattern,"LZX fixture");
  c.memory.write_block(target,fixture.data(),1024);
  c.memory.write_block(src,packed.data(),packed.size());
  c.memory.write_block(ref,pattern.data(),chunk);
  bool available=true;
  auto media=[&](const B* data,unsigned n,unsigned out) {
    return available && n==packed.size() && out==pattern.size() && std::equal(packed.begin(),packed.end(),data);
  };
  c.set_boot_wim(media);
  unsigned path=0;
  U ret=0,field=0;
  U source_arg=src,dest_arg=dst;
  auto enter=[&]() {
    ret=target-(path?0xf2:0x8cc);
    field=sp+(path?0xc8:0x90);
    c.memory.write_block(ret-32,fixture.data()+1024+64*path,64);
    c.memory.write_block(dst,zero.data(),chunk);
    c.write64(sp+0x28,0xfffff80000000000ULL|packed.size()); // dirty upper half
    c.write64(sp+0x30,field);c.write64(field,(0x1234567800000000ULL|pattern.size()));
    c.regs[Cpu::ECX]=ctx;c.regs[Cpu::EDX]=dest_arg;c.regs[Cpu::R8]=pattern.size();
    c.regs[Cpu::R9]=source_arg;c.regs[Cpu::R10]=ref;c.regs[Cpu::ESP]=sp+8;
    c.regs[Cpu::EAX]=123;c.eflags=2;c.eip=ret-5;
    check(c.step()==StepResult::Executed && c.eip==target && c.regs[Cpu::ESP]==sp,"CALL");
  };
  auto execute=[&](bool native,bool corrupt=false) {
    enter();
    check(c.step()==StepResult::Executed && (c.eip==ret)==native,"wrong route");
    if(!native) {
      for(unsigned i=0;i<4500 && c.eip!=ret;++i)check(c.step()==StepResult::Executed,"guest");
    }
    check(c.eip==ret && c.regs[Cpu::ESP]==sp+8 && c.regs[Cpu::EAX]==0,"Win64 result");
    check(c.read64(field)==(0x1234567800000000ULL|pattern.size()),"length and neighbor");
    c.memory.read_block(dst,actual.data(),chunk);
    check(std::equal(pattern.begin(),pattern.end(),actual.begin()),"destination");
    check(std::equal(actual.begin()+pattern.size(),actual.end(),zero.begin()),"destination tail");
    check(c.read8(dst-1)==0xa6 && c.read8(dst+chunk)==0x65,"guard bytes");
    if(corrupt)c.write8(dst+chunk-1,0xcd);
    check(c.step()==StepResult::Executed && c.eip==ret+1,"sample on RET");
  };
  auto refused=[&]() {
    auto n=c.laplace_codec_stats().wim_blocks;
    check(c.step()==StepResult::Executed && c.eip==target+1,"did not fall back");
    check(c.laplace_codec_stats().wim_blocks==n && c.regs[Cpu::EAX]==123,"false success");
    c.memory.read_block(dst,actual.data(),chunk);
    check(actual==zero,"partial store");
  };
  c.write8(dst-1,0xa6);c.write8(dst+chunk,0x65);
  for(unsigned i=0;i<4;++i)execute(false);
  const auto& s=c.laplace_codec_stats();
  check(s.wim_confirmed==1 && s.wim_blocks==0,"four samples");
  for(unsigned i=0;i<63;++i)execute(true);
  execute(false);
  check(s.wim_verified==1 && s.wim_blocks==63,"periodic verification");
  check(s.wim_reused==61 && s.wim_stores==1 && s.wim_reused_bytes==61*chunk,"exact reuse");
  // Even a cache hit requires a valid, byte-identical source.
  available=false;enter();refused();available=true;
  enter();c.write8(src+1000,packed[1000]^1);refused();c.write8(src+1000,packed[1000]);
  enter();c.write8(target+800,0xcc);refused();c.write8(target+800,0x90);
  enter();c.write8(ret+18,0xcc);refused();
  enter();c.write64(sp,ret+2);refused();
  enter();c.write64(sp+0x30,dst);refused();
  enter();c.write64(field,0);refused();
  enter();c.write64(sp+0x28,chunk);refused();
  enter();c.regs[Cpu::R9]=src+1;refused();
  enter();c.write64(0x3018,0);refused();c.write64(0x3018,0x600083);
  // A second virtual page maps the input at a different linear address.
  // Install arguments BEFORE the call, so the span checks see an actual alias.
  c.write64(0x3020,0x83);
  for(auto overlap:{src,ctx,sp,target,ret-32}) {
    dest_arg=0x800000+overlap;
    enter();refused();
    check(c.read64(sp)==ret && c.read64(sp+0x30)==field,"frame touched on alias");
    Buf original(packed.size());
    c.memory.read_block(src,original.data(),original.size());
    check(packed==original,"input touched on alias");
  }
  c.write64(0x3020,0x800083);
  dest_arg=dst;
  enter();c.eflags|=0x400;refused();  // DF was set before the entry instruction.
  enter();c.cr3=0x4000;
  c.write64(0x4000,0x2003);refused();c.cr3=0x1000;
  enter();c.regs[Cpu::ESP]+=16;refused();
  enter();c.cr0|=0x10000U;c.write64(0x3018,0x600081);refused();c.write64(0x3018,0x600083);
  path=1;
  for(unsigned i=0;i<4;++i)execute(false);
  execute(true);
  check(s.wim_confirmed==2 && s.wim_blocks==64 && s.wim_bytes==chunk*64ULL &&
        s.takeovers==64 && s.wim_code_misses==2 && s.wim_misses==2,"accounting");
  // Both callers reached the same already proven pure decoder.
  const auto reused_before=s.wim_reused;
  check(reused_before==62,"second caller verified and shared");
  auto use_pattern=[&](unsigned bytes,unsigned variation=0) {
    pattern.resize(bytes);
    for(unsigned i=0;i<bytes;++i)pattern[i]=B(((i*731U)^(i>>4))&1);
    if(variation)pattern[bytes/2]^=1;
    packed=encode(pattern);
    c.memory.write_block(src,packed.data(),packed.size());
    c.memory.write_block(ref,pattern.data(),pattern.size());
  };
  // This very same caller is already proven for 32 KiB. A short chunk
  // must train separately, including odd and non-word lengths.
  for(unsigned bytes:{20541U,11992U,7768U,3968U}) { use_pattern(bytes);execute(false); }
  check(s.wim_confirmed==3 && !s.wim_partial_blocks,"partial isolation");
  use_pattern(20541);
  for(unsigned i=0;i<3;++i)execute(true);
  check(s.wim_reused==reused_before+1 && s.wim_partial_bytes==3*20541,"short reuse");
  use_pattern(20541,1);execute(true);
  check(s.wim_reused==reused_before+1,"middle changed");
  use_pattern(20541);execute(true);
  check(s.wim_reused==reused_before+2,"original still there");
  for(unsigned bytes:{1025U,7777U,32767U,2048U}) { use_pattern(bytes);execute(true); }
  check(s.wim_partial_blocks==9 && s.wim_partial_bytes==5*20541+1025+7777+32767+2048 &&
        s.wim_bytes==64*chunk+s.wim_partial_bytes && s.wim_blocks==73,"tail ledger");
  check(c.laplace_dispatch_stats().control.reuse_hits==s.wim_reused &&
        c.laplace_dispatch_stats().control.reuse_bytes==s.wim_reused_bytes,"unified ledger");
  use_pattern(chunk);
  enter();c.regs[Cpu::R8]=chunk+1;refused();
  enter();c.regs[Cpu::R8]=0;refused();
  enter();c.regs[Cpu::EDX]=src;refused();
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Observe);
  enter();refused();
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  c.enable_laplace_codecs(false);enter();refused();
  c.enable_laplace_codecs(true);
  // After a source change, neither confirmations nor exact bytes survive.
  c.set_boot_wim(media);
  execute(false,true);
  check(s.wim_invalidated==1 && s.mismatches==1,"failed validation");
  enter();refused();
  // Fail a *periodic* guest check after actual memo hits and revoke the route.
  c.set_boot_wim(media);
  for(unsigned i=0;i<4;++i)execute(false);
  for(unsigned i=0;i<63;++i)execute(true);
  execute(false,true);
  check(s.wim_invalidated==2 && s.mismatches==2 && s.wim_verified==1,"periodic mismatch");
  enter();refused();
  c.set_boot_wim({});
  enter();refused();
  check(s.wim_blocks==136 && s.wim_invalidated==2,"after revocation");
  std::cout<<"WIM_ENTRY_PASS checks="<<checks<<" blocks="<<s.wim_blocks<<" bytes="<<s.wim_bytes
           <<" partial="<<s.wim_partial_blocks<<" reused="<<s.wim_reused<<" verified="<<s.wim_verified<<" intentional_mismatch="<<s.wim_invalidated<<"\n";
}
