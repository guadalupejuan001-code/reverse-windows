#include "vram_bus512.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace bus=reverse_windows::vram_bus;
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void copy_one(std::uint8_t* target,const std::uint8_t* source,std::size_t bytes,bus::Stats& stats,bool enabled){
  bus::transfer(target,source,bytes,stats,enabled);
}
int main(){
  using Clock=std::chrono::steady_clock;
  std::cout<<std::setprecision(10);
  for(auto size:{32U,63U,64U,65U,96U,127U,128U,192U,256U,257U,4096U,65536U}){
    std::vector<std::uint8_t> source(size+64),target(size+64);
    for(std::size_t i=0;i<source.size();++i)source[i]=std::uint8_t(i*73+11);
    const auto iterations=std::max(2000U,16000000U/size);
    for(unsigned trial=0;trial<5;++trial) for(unsigned phase=0;phase<2;++phase){
      const bool enabled=(trial+phase)%2;
      bus::Stats stats;
      const auto start=Clock::now();
      for(unsigned i=0;i<iterations;++i){source[7]=std::uint8_t(i);copy_one(target.data()+3,source.data()+1,size,stats,enabled);}
      const auto ns=std::chrono::duration<double,std::nano>(Clock::now()-start).count();
      if(!std::equal(source.begin()+1,source.begin()+1+size,target.begin()+3))throw std::runtime_error("benchmark bytes differ");
      std::cout<<"{\"schema\":\"vram-bus512-copy-v1\",\"host_only\":true,\"trial\":"<<trial
        <<",\"bytes_per_copy\":"<<size<<",\"iterations\":"<<iterations<<",\"enabled\":"<<(enabled?"true":"false")
        <<",\"ns_total\":"<<ns<<",\"ns_per_copy\":"<<ns/iterations<<",\"beat512_bytes\":"<<stats.beat512_bytes
        <<",\"bulk_bytes\":"<<stats.bulk_bytes<<",\"tail_bytes\":"<<stats.tail_bytes<<",\"exact\":true}\n";
    }
  }
}
