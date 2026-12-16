#include "vram_bus512.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace bus=reverse_windows::vram_bus;
namespace {
std::uint64_t checks=0;
void require(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
void test(){
  bus::Stats stats;
  for(std::size_t n=0;n<=544;++n) for(std::size_t from=0;from<67;from+=7) for(std::size_t to=0;to<67;to+=5){
    std::vector<std::uint8_t> source(768),got(768,0x5a),expected=got;
    for(std::size_t i=0;i<source.size();++i)source[i]=std::uint8_t(i*73+17);
    std::memmove(expected.data()+to,source.data()+from,n);
    bus::transfer(got.data()+to,source.data()+from,n,stats);
    require(got==expected,"unaligned/tail copy changed bytes or guards");
  }
  for(std::size_t n : {1U,63U,64U,65U,127U,128U,129U,255U,256U,257U,4096U}) {
    for(std::size_t delta=0;delta<=70;++delta) for(bool forward : {false,true}) {
      std::vector<std::uint8_t> expected(n+256),got;
      for(std::size_t i=0;i<expected.size();++i)expected[i]=std::uint8_t(i*31+11);
      got=expected;const auto from=forward?0:delta,to=forward?delta:0;
      std::memmove(expected.data()+to,expected.data()+from,n);
      bus::transfer(got.data()+to,got.data()+from,n,stats);
      require(got==expected,"overlap semantics differ from memmove");
    }
  }
  // Put operands immediately before inaccessible pages: a wide beat must never
  // read a byte beyond the requested tail or write past the destination.
  const auto page=std::size_t(sysconf(_SC_PAGESIZE));
  auto* area=static_cast<std::uint8_t*>(mmap(nullptr,page*4,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
  require(area!=MAP_FAILED,"mmap");
  require(mprotect(area+page,page,PROT_NONE)==0&&mprotect(area+page*3,page,PROT_NONE)==0,"guard pages");
  for(std::size_t n=1;n<=257;++n){
    auto* source=area+page-n;auto* target=area+page*3-n;
    std::fill(source,source+n,0x91);std::fill(target,target+n,0);
    bus::transfer(target,source,n,stats);
    require(std::equal(source,source+n,target),"guarded tail");
  }
  munmap(area,page*4);
  require(stats.beat512_bytes,"64-byte payload path unexercised");
  // The optional bulk64 loop classifies its payload as beats/tails; with the
  // default bulk OFF, larger copies must still reach the host bulk mover.
  if(bus::kRefined512&&bus::kBulk512)
    require(stats.bulk_bytes==0&&stats.tail_bytes,"experimental bulk64 path not selected");
  else require(stats.bulk_bytes,"host bulk-copy path unexercised");
  require(stats.bytes==stats.beat512_bytes+stats.tail_bytes+stats.bulk_bytes+stats.overlap_bytes+stats.baseline_bytes,"byte conservation");
}
}
int main(){try{test();std::cout<<"VRAM_BUS512_PASS checks="<<checks<<'\n';return 0;}
catch(const std::exception& e){std::cerr<<"VRAM_BUS512_FAIL "<<e.what()<<'\n';return 1;}}
