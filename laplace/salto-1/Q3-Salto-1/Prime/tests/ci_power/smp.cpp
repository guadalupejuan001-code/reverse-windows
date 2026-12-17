// Exercise the complete captured RawSquare in one BSP and 15 APs. Reuse
// the project's long-mode startup, APIC and processor inspection fixture.
#define main run_divmod_fixture
#include "../ci_mulsub32_smp_test.cpp"
#undef main
#include <fstream>
#include <random>
namespace {
using U=std::uint64_t;
using B=std::uint8_t;
constexpr unsigned workers=16;
U square_smp(bool threaded,bool enabled) {
  PcMachine pc(4U<<20);pc.boot_long_mode_demo();pc.run(4000);
  auto& c=pc.cpu;
  require(c.halted&&c.is_long_mode()&&!c.fault,"entry");
  c.use_windows_x64_profile();
  PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{8,2},true,{},PcMotherboardC06::CpuClock::Experimental4_5THz);
  board.set_law_composer(true,true);
  pc.enable_boot_acceleration();
  c.enable_page_translation_cache();
  c.memory.enable_code_page_versions(true);
  if(threaded)board.enable_threaded_smp(7);
  board.enable_active_clock();board.enable_execution_target();
  install_long_mode_smp_guest(c);
  for(auto f:{"25000","26000"}){
    std::array<B,4096> page;
    std::ifstream in(std::string("pages/")+f+".bin",std::ios::binary);
    require(bool(in.read((char*)page.data(),page.size())),"missing page");
    c.memory.write_block(0x100000+std::stoul(f,nullptr,16),page.data(),page.size());
  }
  // CPUID selects a private 4 KiB area for operands, result and stack.
  std::vector<B> code(kGuest,kGuest+kCommonPrefix);
  const B prologue[]={
    0xc1,0xe6,12,0x81,0xc6,0,0,4,0,     // shl esi,12; add esi,40000h
    0x48,0x8d,0xa6,0x80,15,0,0,          // lea rsp,[rsi+f80h]
    0x48,0x89,0xf1,0xba,4,0,0,0,        // rcx=src, edx=4
    0x4c,0x8d,0x86,0,4,0,0,0xe8};        // r8=src+400h, call
  code.insert(code.end(),std::begin(prologue),std::end(prologue));
  const unsigned rel=0x125a80-(kSmpEntry+code.size()+4);
  for(unsigned i=0;i<4;++i)code.push_back(B(rel>>(8*i)));
  code.push_back(0xfa);code.push_back(0xf4);
  c.memory.write_block(kSmpEntry,code.data(),code.size());
  c.write64(0x2018,0x6003);
  c.write64(0x6000+((kLapic>>21)&511)*8,kLapic|0x83);
  std::array<std::array<U,64>,workers> expected{};
  std::mt19937_64 gen(0x1321401);
  for(unsigned id=0;id<workers;++id) {
    const U p=0x40000+4096*id;
    std::array<U,32> x;
    for(unsigned i=0;i<x.size();++i){x[i]=id==0?~U(0):gen();c.write64(p+i*8,x[i]);}
    auto& t=expected[id];
    for(unsigned i=0;i<x.size();++i) {
      U carry=0;
      for(unsigned j=0;j<x.size();++j){
        auto z=static_cast<unsigned __int128>(x[i])*x[j]+t[i+j]+carry;
        t[i+j]=U(z);carry=U(z>>64);
      }
      t[i+x.size()]=carry;
    }
  }
  c.write32(kLapic+0xf0,0x1ff);c.eip=kSmpEntry;c.eflags=2;c.halted=false;
  for(unsigned id=1;id<workers;++id) {
    c.write32(kLapic+0x310,id<<24);c.write32(kLapic+0x300,0xc500);
    c.write32(kLapic+0x300,0x8500);c.write32(kLapic+0x300,0x0600|kStartupVector);
  }
  board.inspect_configured_processors([&](const Cpu& proc){const_cast<Cpu&>(proc).enable_ci_mulsub32_hook(enabled);});
  using Clock=PcMachine::RunClock;
  const auto before=board.total_processor_steps();
  const auto start=Clock::now();
  while(!c.fault&&!board.faulted_cpu()&&(!c.halted||board.secondary_can_run())) {
    const auto now=Clock::now();
    require(now-start<std::chrono::seconds(30),"stalled");
    board.run(UINT32_MAX,now+std::chrono::milliseconds(8));
  }
  const auto steps=board.total_processor_steps()-before;
  require(!c.fault&&!board.faulted_cpu()&&board.processors_started()==workers,"cpu state");
  U hits=0,ap=0;
  board.inspect_started_processors_with_id([&](const Cpu& proc,unsigned id) {
     require(proc.halted&&proc.eip==kSmpEntry+code.size(),"return");
     U n=proc.ci_mulsub32_stats().power_steps();
     if(n)++hits;
     if(id)ap+=n;
     for(unsigned j=0;j<64;++j)
       require(c.read64(0x40400+4096*id+8*j)==expected[id][j],"square");
     return false;
  });
  const auto boot=c.ci_mulsub32_stats().power_steps();
  std::cout<<"SMP_SQUARE threaded="<<threaded<<" enabled="<<enabled<<" retired="<<steps
           <<" workers="<<workers<<" accelerated="<<hits<<" boot="<<boot<<" ap="<<ap<<std::endl;
  require(board.secondary_crypto_work().ci_mulsub32.power_steps()==ap,"accounting");
  require(enabled?(boot&&ap):(!boot&&!ap),"activation");
  return steps;
}
}
int main(){
 try{
  const U retired=square_smp(false,false);
  require(retired==square_smp(false,true)&&retired==square_smp(true,true),"retired");
  std::cout<<"CI_SMP_SQUARE_PASS\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
