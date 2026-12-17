#include "x86_cpu.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::MemoryFabric;
constexpr std::uint64_t logical_bytes=64ULL<<30,seed=0xfedcba9876543210ULL;
std::atomic<std::uint64_t> checks{0};
void require(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
std::uint64_t splitmix(std::uint64_t coordinate) {
  auto value=seed+(coordinate+1)*0x9e3779b97f4a7c15ULL;
  value=(value^(value>>30))*0xbf58476d1ce4e5b9ULL;
  value=(value^(value>>27))*0x94d049bb133111ebULL;
  return value^(value>>31);
}
std::uint8_t pattern_byte(unsigned kind,std::uint64_t i) {
  if(kind==0)return 0x5a;
  if(kind==1)return std::uint8_t(splitmix(0x100000+i/8)>>(8*(i%8)));
  // A different nonperiodic stream makes payloads that cannot be reduced to
  // the one SplitMix64 coordinate rule recognized by the seeded writer.
  auto bits=i+0x123456789abcdef0ULL;
  bits^=bits<<13;bits^=bits>>7;bits^=bits<<17;
  bits*=0xd1342543de82ef95ULL;
  return std::uint8_t((bits>>11)^(bits>>37)^bits);
}
void read_exact(Cpu& cpu,std::uint64_t address,const std::uint8_t* expected,std::size_t n) {
  std::vector<std::uint8_t> actual(n);
  require(cpu.try_read_ram_block(address,actual.data(),unsigned(n)),"CPU RAM block read refused");
  require(std::equal(actual.begin(),actual.end(),expected),"Shared CPU bus changed payload bytes");
}

void run_profile(bool seeded) {
  MemoryFabric memory(logical_bytes,32ULL<<20);
  if(seeded)memory.configure_seeded_field(seed,1ULL<<20,true);
  else memory.configure_qram_packed();
  Cpu first(memory),second(memory);
  first.a20_enabled=second.a20_enabled=true;
  std::mutex bus;
  require(memory.size()==logical_bytes&&!memory.has_page_backing(),"64GiB logical QRAM must have no page backing");
  std::uint64_t cases=0;
  for(unsigned kind=0;kind<3;++kind)for(unsigned n:{1U,2U,4U,8U,16U,32U,64U})for(unsigned offset:{0U,3U,4093U}) {
    // Above 4GiB tests the full physical address type of both CPU bus ports.
    const auto region=(4ULL<<30)+(cases+1)*0x10000;
    std::array<std::uint8_t,8192> expected{};
    for(std::size_t i=0;i<expected.size();++i)expected[i]=pattern_byte(kind,i);
    std::lock_guard<std::mutex> lock(bus);
    require(first.try_write_ram_block(region,expected.data(),expected.size()),"First CPU initializes rule/dense state");
    read_exact(second,region,expected.data(),expected.size());
    std::array<std::uint8_t,64> modification{};
    for(unsigned i=0;i<n;++i)modification[i]=std::uint8_t((kind+1)*31+i*13);
    // Both neighboring bytes plus all other bytes in the two pages are guard
    // bytes: equality is checked over the complete 8192-byte region.
    require(first.try_write_ram_block(region+offset,modification.data(),n),"First CPU writes selected width");
    std::copy_n(modification.begin(),n,expected.begin()+offset);
    read_exact(second,region+offset,expected.data()+offset,n);
    for(unsigned i=0;i<n;++i)modification[i]^=0xa5;
    require(second.try_write_ram_block(region+offset,modification.data(),n),"Second CPU modifies shared rule bytes");
    std::copy_n(modification.begin(),n,expected.begin()+offset);
    read_exact(first,region,expected.data(),expected.size());
    ++cases;
  }
  require(cases==63,"Every representation/size/alignment combination executed");
  if(seeded)require(memory.seeded_field()&&memory.field_writes()&&memory.field_seed()==seed,
      "Generated-field configuration must survive all transfers");
  const auto compact=memory.write_field_stats();
  require(memory.metrics().pattern_pages+memory.metrics().pattern_delta_pages>0,
      "Pattern or delta rules must exist after pattern transfers");
  if(seeded)require(compact.compacted_pages>0,"Seeded writes must actually compact at least one page");

  // Two host workers issue operations through two distinct Cpu objects. The
  // motherboard's owner mutex is reproduced explicitly: one transaction at
  // a time. This tests coherence/ownership, not lock-free memory semantics.
  constexpr std::uint64_t shared=(8ULL<<30)+0xffd;
  std::array<std::uint8_t,64> expected{};
  require(first.try_write_ram_block(shared,expected.data(),expected.size()),"Initialize shared contention bytes");
  std::atomic<bool> start{false};
  std::array<std::exception_ptr,2> errors{};
  auto worker=[&](unsigned id,Cpu& cpu){
    try {
      while(!start.load(std::memory_order_acquire))std::this_thread::yield();
      for(unsigned iteration=0;iteration<2000;++iteration){
        std::lock_guard<std::mutex> lock(bus);
        std::array<std::uint8_t,64> observed{};
        require(cpu.try_read_ram_block(shared,observed.data(),observed.size()),"Contended CPU read");
        require(observed==expected,"Other CPU's preceding transaction must be fully visible");
        const auto width=std::array<unsigned,7>{1,2,4,8,16,32,64}[iteration%7];
        for(unsigned i=0;i<width;++i)expected[i]=std::uint8_t(expected[i]+id+1);
        require(cpu.try_write_ram_block(shared,expected.data(),width),"Contended CPU write");
      }
    }catch(...){errors[id]=std::current_exception();}
  };
  std::thread a(worker,0,std::ref(first)),b(worker,1,std::ref(second));
  start.store(true,std::memory_order_release);a.join();b.join();
  for(const auto& error:errors)if(error)std::rethrow_exception(error);
  read_exact(first,shared,expected.data(),expected.size());
  read_exact(second,shared,expected.data(),expected.size());
  const auto m=memory.metrics();
  require(m.logical_bytes==logical_bytes&&!memory.has_page_backing()&&
      !m.backing_reads&&!m.backing_writes&&!m.spilled_pages,"No RAM pages may be sent to QSSD/backing");
  std::cout<<"QRAM_TWO_CPU_PROFILE_PASS profile="<<(seeded?"seeded":"packed")
    <<" width_bits="<<MemoryFabric::kRamBusBits<<" cases="<<cases
    <<" shared_transactions=4000 logical_bytes="<<m.logical_bytes<<" allocated_bytes="<<m.allocated_bytes
    <<" metadata_bytes="<<m.metadata_bytes<<" pattern_pages="<<m.pattern_pages
    <<" pattern_delta_pages="<<m.pattern_delta_pages<<" compacted_pages="<<compact.compacted_pages
    <<" backing_reads=0 backing_writes=0\n";
}
}
int main()try{
  static_assert(MemoryFabric::kUsesStateRam&&MemoryFabric::kRamBusBits==MUNDO_X_RAM_BUS_BITS);
  run_profile(false);run_profile(true);
  std::cout<<"QRAM_TWO_CPU_PASS checks="<<checks<<" profiles=2 cases=126 shared_transactions=8000"
    <<" owner_mutex=1 actual_guest_instructions=0 android_executed=0\n";
  return 0;
}catch(const std::exception& error){std::cerr<<"QRAM_TWO_CPU_FAIL "<<error.what()<<'\n';return 1;}
