#define main original_130
#include "../w130/series_test.cpp"
#undef main

// For each program, compare its scalar behaviour on two different live-in
// states inside one inferred equivalence class. Flip every required input bit
// in turn and require the guard to withdraw. Then evaluate native decisions.
int main() {
  auto base=std::make_unique<PcMachine>(32U<<20),native=std::make_unique<PcMachine>(32U<<20);
  boot(*base);boot(*native,true);
  auto& ref=base->cpu; auto& cpu=native->cpu;
  cpu.set_law_composer(true);
  using Law=ether_arm64::Terminal;
  std::mt19937_64 rand(1326);
  unsigned short_programs=0,extended=0,executions=0,actual=0,short_hits=0;
  for(unsigned op=0;op<12;++op)for(unsigned cond=0;cond<16;++cond)for(unsigned w:{4u,8u}) {
    Bytes program;
    auto emit=[&](std::initializer_list<std::uint8_t> bytes){program.insert(program.end(),bytes);};
    auto imm=std::uint8_t(rand()|1);
    if(w==8)emit({0x48});
    switch(op) {
      case 0:emit({0x85,0xc0});break; // TEST eax,eax
      case 1:emit({0x39,0xd0});break; // CMP eax,edx
      case 2:emit({0x39,0xc0});break; // CMP eax,eax
      case 3:emit({0xf7,0xc0,imm,0,0,0});break;
      case 4:emit({0x83,0xe0,imm,0x85,0xc0});break;
      case 5:emit({0x83,0xc8,imm,0x85,0xc0});break;
      case 6:emit({0x31,0xc0,0x89,0xc1});break;
      case 7:emit({0x29,0xc0,0x89,0xc2});break;
      case 8:emit({0x83,0xe0,imm,0x09,0xd0});break;
      case 9:emit({0x89,0xc1,0x83,0xe0,imm});break;
      case 10:emit({0x39,0x03});break;
      default:emit({0x3b,0x13});break;
    }
    emit({std::uint8_t(0x70|cond),8});
    const auto b=ether_arm64::decode(program.data(),program.size(),code);
    Law law;
    if(b.size!=program.size() || !law.infer(b))continue;
    ++cases;
    if(b.count==2)++short_programs;
    load(cpu,program);load(ref,program);
    auto input=cpu.regs;
    for(auto& r:input)r=rand();
    input[3]=data0;
    U ram=rand();
    ref.write64(data0,ram);cpu.write64(data0,ram);
    Law::Point p;
    p.begin(law.reads,input.data());
    p.commit(0,input.data(),0,0);
    for(unsigned i=0,m=law.reads;m;m&=m-1,++i) {
      const auto index=__builtin_ctz(m);
      for(unsigned bit=0;bit<64;++bit){
        auto other=input;other[index]^=U(1)<<bit;
        bool changed=false;
        auto covered=p.covers(law,other.data(),changed);
        check(covered==!(law.support[i]&(U(1)<<bit)) && (!covered || changed),"bit support");
      }
    }
    for(unsigned sample=0;sample<64;++sample){
      auto other=input;
      for(unsigned i=0,m=law.reads;m;m&=m-1,++i)other[__builtin_ctz(m)]^=rand()&~law.support[i];
      bool changed=false;
      check(p.covers(law,other.data(),changed),"equivalence");
      extended+=changed;
      auto flags=U(2)|(rand()&0x8d5);
      auto run=[&](auto initial){
        ref.eip=code; ref.regs=initial;ref.eflags=flags;
        for(unsigned j=0;j<b.count;++j)scalar(ref);
      };
      run(input);
      auto expected=other;
      for(auto m=law.writes;m;m&=m-1)expected[__builtin_ctz(m)]=ref.regs[__builtin_ctz(m)];
      U end=ref.eip,f=ref.eflags;
      run(other);
      check(ref.eip==end && ref.eflags==f && ref.regs==expected,"scalar disagreement");
      if(!Cpu::ether_arm64_host())continue;
      cpu.eip=code;cpu.regs=other;cpu.eflags=flags;
      auto& ev=cpu.evolution_stats(); auto a=ev.terminal_extended,s=ev.terminal_short;
      auto n=cpu.try_ether_arm64_block(b.count);
      cpu.materialize_ether_flags();
      check(n==b.count && cpu.regs==ref.regs && cpu.eip==ref.eip && cpu.eflags==ref.eflags,"native result");
      actual+=ev.terminal_extended!=a;
      short_hits+=ev.terminal_short!=s;
      ++executions;
    }
  }
  check(cases>=288 && extended>=8000 && short_programs>=96,"missing programs");
  if(Cpu::ether_arm64_host())check(executions && actual && short_hits,"native admission");
  std::cout<<"SUPPORT_PASS checks="<<checks<<" programs="<<cases<<" short="<<short_programs
    <<" changed="<<extended<<" native="<<executions<<" extended="<<actual<<" short_hits="<<short_hits<<"\n";
}
