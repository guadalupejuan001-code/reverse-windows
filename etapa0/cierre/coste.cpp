// A/B on a single host and core. The clock covers JIT dispatch only.
#include "laplace_crypto_probe.hpp"
#include <chrono>
#include <iostream>
using namespace reverse_windows::laplace_probe;
int main(int argc,char** argv) {
  if (!Cpu::ether_arm64_host()||argc!=2) return 1;
  auto m=guest();auto& c=m->cpu;c.enable_ether_arm64_blocks(true);
  const unsigned budget=std::stoul(argv[1]);
  const std::uint8_t code[]={0x83,0xc0,1,0x31,0xc3,0x8d,0x76,1,0xd1,0xc2,0xff,0xc9,0x75,0xf2};
  c.memory.write_block(entry,code,sizeof(code));c.eip=entry;c.regs[1]=0x70000000;
  auto run=[&](unsigned calls) {
    for (unsigned i=0;i<calls;++i)
      if (!c.try_ether_arm64_block(budget) && c.step()!=StepResult::Executed)
        throw std::runtime_error("retirement failure");
  };
  run(2500);auto before=c.ether_arm64_stats().steps;
  auto start=std::chrono::steady_clock::now();run(100000);auto stop=std::chrono::steady_clock::now();
  const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count();
  if (c.ether_arm64_stats().steps==before) return 2;
  std::cout<<ns<<' '<<c.ether_arm64_stats().steps-before<<' '<<c.eip<<' '<<c.regs[0]<<' '<<c.regs[1]<<' '<<c.regs[3]<<' '<<c.regs[6]<<'\n';
}
