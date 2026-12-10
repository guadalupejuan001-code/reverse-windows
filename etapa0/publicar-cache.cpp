// Time the cache publication routine in the exact source used by APK 108.
#include "laplace_crypto_probe.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace cosmic_pc::ether_arm64;
using Clock = std::chrono::steady_clock;

void measure(unsigned sets, unsigned payloads) {
  Cache cache(Cache::kLogicalBytes);
  Block block{};
  block.count = 2;
  block.instructions[0].kind = Instruction::Move;
  block.instructions[1].kind = Instruction::Move;
  std::vector<Cache::DecodedBlock*> entries;
  std::array<unsigned, Cache::kSets> occupied{};
  for (std::uint64_t rip=0; entries.size()<payloads; ++rip) {
    const auto index = translation_cache_set_index(rip, Cache::kLogicalBytes);
    if (index>=sets || occupied[index]>=payloads/sets+(index<payloads%sets)) continue;
    auto lookup = cache.lookup(rip);
    if (!lookup) throw std::runtime_error("cache lookup");
    cache.remember_decoded(lookup->entry, block);
    entries.push_back(lookup->entry.decoded.get());
    ++occupied[index];
  }
  if (cache.allocated_sets()!=sets || cache.decoded_payloads()!=payloads) throw std::runtime_error("wrong occupancy");
  for (unsigned active : {1U, std::min(128U,payloads),payloads}) {
    std::vector<std::int64_t> ns;
    for (unsigned i=0;i<111;++i) {
      for (unsigned j=0;j<active;++j) ++entries[(i+std::uint64_t(j)*payloads/active)%payloads]->committed_rounds;
      auto start=Clock::now();
      auto totals=cache.publish_rounds();
      auto end=Clock::now();
      if (totals.retired!=2*active) throw std::runtime_error("lost retirements");
      if(i>=10) ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count());
    }
    std::sort(ns.begin(),ns.end());
    std::cout<<sets<<','<<payloads<<','<<active<<','<<ns[50]<<','<<ns[95]<<'\n';
    if(payloads==1) break;
  }
}

int main(){
  std::cout<<"sets,payloads,bloques_con_retiros,mediana_ns,p95_ns\n";
  measure(1,1);
  measure(1024,2560);
  measure(8147,20814);
}
