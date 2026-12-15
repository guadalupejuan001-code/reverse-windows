// Differential execution over changing code, RAM and flags at a hot site.
// This runs only on synthetic arithmetic programs in two private demo VMs.
#define main original_130
#include "../w130/series_test.cpp"
#undef main
#include <iomanip>
#include <sstream>

namespace {
struct Corpus {
  std::vector<Bytes> blocks;
  std::vector<unsigned> skip;
  std::vector<unsigned> cc;
  unsigned slot=0;
  Bytes build(unsigned mask, bool edit) const {
    Bytes text;
    for(unsigned k=0;k<blocks.size();++k) {
      if(!(mask>>k&1))continue;
      const auto& block=blocks[k];
      text.insert(text.end(),block.begin(),block.end());
      auto cond=cc[k]^(edit && k==slot ? 1U:0U);
      text.push_back(std::uint8_t(0x70U|cond));
      unsigned next=k+1;
      while(next<blocks.size() && !(mask>>next&1))++next;
      const auto offset=next<blocks.size() && skip[k] ? blocks[next].size()+2 : 0;
      text.push_back(std::uint8_t(offset));
    }
    return text;
  }
};
Corpus generate(U seed) {
  Corpus p;
  std::mt19937_64 r(seed);
  const unsigned count=5+r()%7;
  for(unsigned k=0;k<count;++k) {
    Bytes b;
    auto put=[&](std::initializer_list<unsigned> ops){
      for(auto x:ops)b.push_back(std::uint8_t(x));
    };
    unsigned imm=r()&255;
    switch((k==0 && seed%4==0)?0:r()%13){
      case 0: put({0x48,0x85,0xc0});break;                         // test
      case 1: put({0x48,0x8b,0x03,0x48,0x39,0xd0});break;          // guarded read
      case 2: put({0x48,0x89,0x43,0x08,0x48,0x85,0xc9});break;     // write boundary
      case 3: put({0x48,0x89,0xd0,0x48,0x83,0xe0,imm});break;
      case 4: put({0x48,0x31,0xc0,0x48,0x01,0xc8,0x48,0x83,0xc0,imm});break;
      case 5: put({0x48,0x8b,0x53,8,0x48,0x21,0xc2});break;
      case 6: put({0x48,0x89,0xce,0x48,0x83,0xf6,imm,0x48,0x39,0xc6});break;
      case 7: put({0x80,0xe0,imm,0x84,0xc0});break;
      case 8: put({0x66,0x83,0xc2,imm,0x66,0x39,0xd0});break;
      case 9: put({0x48,0x8d,0x44,0x51,imm,0x48,0x85,0xc0});break;
      case 10:put({0xf6,0xc1,imm});break;
      case 11:put({0x89,0xd0,0x09,0xc8,0x83,0xf8,imm});break;
      default:put({0x48,0x89,0xc2,0x48,0x83,0xea,imm,0x48,0x83,0xc2,imm});break;
    }
    p.blocks.push_back(std::move(b));
    p.cc.push_back(r()%16);
    p.skip.push_back(r()%3!=0);
  }
  p.slot=r()%count;
  return p;
}
struct Totals {
 U runs=0,grants=0,steps=0,edits=0,ram=0,bus=0,refusals=0,links=0,inside=0,
   chain=0,consults=0,reads=0,shorts=0,extended=0,sub=0,terminal=0;
};
struct VM {
 std::unique_ptr<PcMachine> first=std::make_unique<PcMachine>(32U<<20);
 std::unique_ptr<PcMachine> second=std::make_unique<PcMachine>(32U<<20);
 Cpu& cpu=first->cpu;
 Cpu& ref=second->cpu;
 cosmic_pc::BusMutex mutex;
 VM() {
   boot(*first,true);
   boot(*second);
   cpu.set_law_composer(true);
   cpu.enable_laplace_circuit(true);
   cpu.enable_private_laws(true);
 }
 void totals(Totals& t) {
   auto& e=cpu.evolution_stats();
   t.links+=cpu.ether_arm64_stats().chain_links;
   t.inside+=e.chain_inside;t.chain+=e.chain_answers;t.consults+=e.chain_consults;
   t.reads+=e.terminal_read_steps;t.shorts+=e.terminal_short;t.extended+=e.terminal_extended;
   t.terminal+=e.terminal_steps;t.sub+=e.substitution_steps;
 }
 std::string run(U seed,const Corpus& p,unsigned mask,Totals& t) {
   std::mt19937_64 rng(seed^0x69cb30U);
   const auto data=data0+8*(seed%13);
   const bool bus=seed&1;
   Cpu::set_ether_memory_chains((seed&2)!=0);
   auto inputs=cpu.regs;
   for(auto& v:inputs)v=rng();
   inputs[3]=data;
   for(auto* c:{&cpu,&ref}) {
     c->write64(data,inputs[0]);
     c->write64(data+8,inputs[2]);
   }
   Bytes text;
   for(unsigned rep=0;rep<96;++rep) {
     if(rep==0 || rep==45 || rep==79) {
       text=p.build(mask,rep==45);
       for(auto* c:{&cpu,&ref})load(*c,text);
       if(rep)++t.edits;
     }
     if(rep==28 || rep==40 || rep==72 || rep==91) {
       const auto word=rng();
       for(auto* c:{&cpu,&ref})c->write64(data,word);
       ++t.ram;
     }
     ++t.runs;
     if(bus)++t.bus;
     auto state=inputs;
     state[9]=rng();
     if(rep%11==4)state[2]^=U(1)<<(rng()%64);
     if(rep%5==3)state[1]^=rng()&~U(255);
     if(rep%7==0)state[0]=rng();
     U flags=2|(rng()&0x8d5);
     for(auto* c:{&cpu,&ref}) {
       c->regs=state; c->eflags=flags; c->eip=code;
     }
     for(unsigned turn=0;cpu.eip!=code+text.size();++turn) {
       const unsigned grant=(rep%13==0 || rep%13==7)?1+rng()%19:64;
       const auto origin=cpu.eip, before=cpu.instructions;
       unsigned n=0;
       if(turn<64 && origin>=code && origin<code+text.size()) {
         std::unique_lock<cosmic_pc::BusMutex> lock(mutex,std::defer_lock);
         if(bus)lock.lock();
         n=cpu.try_ether_arm64_block(grant,bus?&lock:nullptr);
         if(bus && !lock.owns_lock())throw std::runtime_error("bus grant not returned");
       }
       std::string fault;
       if(turn>=64 || origin<code || origin>=code+text.size())fault="control";
       else if(n>grant || cpu.instructions-before!=n)fault="grant";
       if(!n && fault.empty()) {
         ++t.refusals;
         if(cpu.step()!=StepResult::Executed)fault="scalar fallback";
         n=1;
       }
       if(fault.empty())for(unsigned j=0;j<n;++j)if(ref.step()!=StepResult::Executed){fault="reference";break;}
       cpu.materialize_ether_flags();
       ++t.grants;
       t.steps+=n;
       if(fault.empty() && (cpu.fault || ref.fault || cpu.halted || ref.halted))fault="unexpected stop";
       if(fault.empty() && cpu.eip!=ref.eip)fault="rip";
       if(fault.empty() && cpu.eflags!=ref.eflags)fault="flags";
       if(fault.empty() && cpu.instructions!=ref.instructions)fault="count";
       if(fault.empty() && cpu.regs!=ref.regs)fault="registers";
       if(fault.empty() && (cpu.read64(data)!=ref.read64(data)||cpu.read64(data+8)!=ref.read64(data+8)))fault="memory";
       if(!fault.empty()) {
         std::ostringstream o;
         o<<fault<<" seed="<<seed<<" mask="<<mask<<" rep="<<rep<<" grant="<<grant<<" turn="<<turn
          <<" n="<<n<<" origin="<<std::hex<<origin<<" rip="<<cpu.eip<<"/"<<ref.eip
          <<" flags="<<cpu.eflags<<"/"<<ref.eflags<<" bytes=";
         for(auto x:text)o<<std::setw(2)<<std::setfill('0')<<unsigned(x);
         for(unsigned i=0;i<16;++i)if(cpu.regs[i]!=ref.regs[i])o<<" r"<<i<<"="<<cpu.regs[i]<<"/"<<ref.regs[i];
         return o.str();
       }
     }
   }
   return {};
 }
};
}
int main(int argc,char** argv) {
  if(!Cpu::ether_arm64_host())throw std::runtime_error("native ARM64 required");
  const U from=argc>1?std::stoull(argv[1]):1327000;
  const unsigned count=argc>2?std::stoul(argv[2]):4096;
  Totals t;
  for(unsigned batch=0;batch<count;batch+=128) {
    VM vm;
    for(unsigned id=batch;id<std::min(count,batch+128);++id) {
      const U seed=from+id;
      auto p=generate(seed);
      auto mask=(1u<<p.blocks.size())-1;
      auto diff=vm.run(seed,p,mask,t);
      if(diff.empty())continue;
      std::cout<<"MISMATCH "<<diff<<std::endl;
      auto repro=[&](unsigned m){VM clean; Totals u;return clean.run(seed,p,m,u);};
      const auto same=[&](std::string x){return !x.empty() && x.substr(0,x.find(' '))==diff.substr(0,diff.find(' '));};
      if(same(repro(mask))) {
        for(unsigned i=0;i<p.blocks.size();++i) {
          auto m=mask&~(1U<<i);
          if(m && same(repro(m)))mask=m;
        }
        std::cout<<"REDUCED "<<repro(mask)<<std::endl;
      } else std::cout<<"HISTORY from="<<from+batch<<" count="<<id-batch+1<<std::endl;
      return 1;
    }
    vm.totals(t);
  }
  std::cout<<"CHAINS from="<<from<<" programs="<<count<<" runs="<<t.runs<<" grants="<<t.grants
           <<" steps="<<t.steps<<" bus_runs="<<t.bus<<" code_changes="<<t.edits<<" ram_changes="<<t.ram
           <<" fallback="<<t.refusals<<" links="<<t.links<<" consults="<<t.consults<<" chain_steps="<<t.chain
           <<" inside="<<t.inside<<" read_steps="<<t.reads<<" short_steps="<<t.shorts<<" extended="<<t.extended
           <<" substitution="<<t.sub<<" terminal="<<t.terminal<<" mismatches=0"<<std::endl;
  if(count>=4096 && (!t.inside || !t.reads || !t.extended || !t.terminal || !t.bus ||
     t.inside>t.chain || t.chain>t.terminal+t.sub))return 2;
}
