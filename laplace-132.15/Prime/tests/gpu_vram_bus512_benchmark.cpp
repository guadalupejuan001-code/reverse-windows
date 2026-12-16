#include "graphics_memory.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

using reverse_windows::GpuVram;
namespace {
#ifdef PRIME_VRAM_BASELINE_7406
constexpr bool compiled = false;
constexpr const char* implementation = "prime7406";
constexpr const char* variant = "baseline";
constexpr bool symmetric_accounting = false;
std::array<std::uint64_t,7> counters(const GpuVram&){return {};}
void select_transport(GpuVram&,bool){}
#else
constexpr bool compiled = GpuVram::bus512_compiled();
#if defined(TRANSPORT_BENCH_ALPHA) && TRANSPORT_BENCH_ALPHA
constexpr const char* implementation = "alpha-v1";
constexpr bool symmetric_accounting = false;
#else
constexpr const char* implementation = "candidate";
constexpr bool symmetric_accounting = true;
#endif
constexpr const char* variant = compiled ? "experimental" : "default";
std::array<std::uint64_t,7> counters(const GpuVram& vram){const auto& s=vram.bus_stats();return {s.calls,s.bytes,s.beat512_bytes,s.tail_bytes,s.bulk_bytes,s.overlap_bytes,s.baseline_bytes};}
void select_transport(GpuVram& vram,bool enabled){vram.set_bus512_enabled(enabled);}
#endif
const char* accounting(bool enabled){
  if(!compiled)return "off";
  if(symmetric_accounting)return "enabled-and-disabled-stats";
  return enabled?"alpha-enabled-only-stats":"alpha-disabled-no-stats";
}
const char* payload_path(unsigned size,bool enabled){
  if(!compiled||!enabled)return compiled&&symmetric_accounting?"resident-read+libc-memmove":"resident-read+libc-memcpy";
#if defined(REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT) && REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT
  if(size==64)return "resident-read+snapshot64";
  if(size<=128)return "resident-read+edges64-snapshot";
#if defined(REVERSE_WINDOWS_VRAM_BUS512_BULK) && REVERSE_WINDOWS_VRAM_BUS512_BULK
  return "resident-read+bulk64-forward";
#endif
#endif
  return size==64?"resident-read+snapshot64":"resident-read+shared-libc-memmove";
}
struct Temporary {
  std::filesystem::path path;
  Temporary(){auto n=(std::filesystem::temp_directory_path()/"prime-vram-bus-bench-XXXXXX").string();if(!mkdtemp(n.data()))throw std::runtime_error("mkdtemp");path=n;}
  ~Temporary(){std::error_code ignored;std::filesystem::remove_all(path,ignored);}
};
}
int main(int argc,char** argv){try{
  unsigned first_trial=0,trials=5,byte_budget=16000000;
  for(int arg=1;arg<argc;arg+=2){
    if(arg+1==argc)throw std::runtime_error("missing option value");
    const std::string option=argv[arg],value=argv[arg+1];
    if(value.empty()||value.front()=='-')throw std::runtime_error("expected unsigned option value");
    std::size_t used=0;const auto parsed=std::stoull(value,&used);
    if(used!=value.size()||parsed>1073741824ULL)throw std::runtime_error("invalid option value");
    if(option=="--trial"){first_trial=unsigned(parsed);trials=1;}
    else if(option=="--byte-budget"&&parsed)byte_budget=unsigned(parsed);
    else throw std::runtime_error("unknown or invalid option");
  }
  using Clock=std::chrono::steady_clock;
  Temporary tmp;GpuVram vram(tmp.path/"data.rqvd");
#ifndef PRIME_VRAM_BASELINE_7406
  // A default build must reject the runtime opt-in and keep zero counters.
  select_transport(vram,true);
  if(vram.bus512_enabled()!=compiled)throw std::runtime_error("compiled transport selection");
  select_transport(vram,false);
#endif
  std::vector<std::uint8_t> input(1024U*1024U),output(65536);
  std::uint64_t rng=0xd91f2783ac5b602eULL;
  for(auto& b:input){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;b=std::uint8_t(rng);}
  if(vram.write(0,input.data(),input.size())!=GpuVram::Result::Complete)throw std::runtime_error("initial durable write");
  const auto journal=vram.journal_bytes(),commits=vram.commits();
  std::cout<<std::setprecision(10);
  for(const auto size:{64U,65U,96U,127U,128U,256U,4096U,65536U}){
    const auto iterations=std::max(2000U,byte_budget/size);
    for(unsigned trial=first_trial;trial<first_trial+trials;++trial)for(unsigned phase=0;phase<(compiled?2U:1U);++phase){
      const bool enabled=compiled&&((trial+phase)%2);select_transport(vram,enabled);
      const auto before=counters(vram);std::size_t at=0;
      const auto started=Clock::now();
      for(unsigned i=0;i<iterations;++i){
        at=(std::size_t(i)*193+1)%(input.size()-size+1);
        if(vram.read(at,output.data(),size)!=GpuVram::Result::Complete)throw std::runtime_error("resident read");
#if defined(__GNUC__) || defined(__clang__)
        asm volatile("" : : "r"(output.data()),"r"(size) : "memory");
#endif
      }
      const auto ns=std::chrono::duration<double,std::nano>(Clock::now()-started).count();
      if(!std::equal(input.begin()+at,input.begin()+at+size,output.begin()))throw std::runtime_error("read bytes differ");
      std::uint64_t checksum=1469598103934665603ULL,expected_checksum=checksum;
      for(unsigned byte=0;byte<size;++byte){checksum=(checksum^output[byte])*1099511628211ULL;expected_checksum=(expected_checksum^input[at+byte])*1099511628211ULL;}
      if(checksum!=expected_checksum)throw std::runtime_error("read checksum differs");
      if(vram.journal_bytes()!=journal||vram.commits()!=commits)throw std::runtime_error("read changed durable data");
      const auto after=counters(vram);
      const auto accounted_calls=compiled&&(enabled||symmetric_accounting)?std::uint64_t(iterations):0;
      const auto accounted_bytes=accounted_calls*size;
      if(after[0]-before[0]!=accounted_calls||after[1]-before[1]!=accounted_bytes)
        throw std::runtime_error("resident payload/call accounting differs from selected policy");
      std::uint64_t category_bytes=0;
      for(unsigned category=2;category<7;++category)category_bytes+=after[category]-before[category];
      if(category_bytes!=accounted_bytes)throw std::runtime_error("payload category conservation");
      if(compiled&&symmetric_accounting&&after[6]-before[6]!=(enabled?0:accounted_bytes))
        throw std::runtime_error("runtime route descriptor");
      std::cout<<"{\"schema\":\"gpu-vram-resident-bus512-v1\",\"host_only\":true,\"implementation\":\""<<implementation
        <<"\",\"variant\":\""<<variant<<"\",\"compiled\":"<<(compiled?"true":"false")<<",\"trial\":"<<trial
        <<",\"accounting\":\""<<accounting(enabled)<<"\",\"path\":\""<<payload_path(size,enabled)<<'"'
        <<",\"bytes_per_read\":"<<size<<",\"iterations\":"<<iterations<<",\"enabled\":"<<(enabled?"true":"false")
        <<",\"resident_input_bytes\":"<<input.size()<<",\"checksum\":\""<<checksum<<"\",\"expected_checksum\":\""<<expected_checksum<<'"'
        <<",\"ns_total\":"<<ns<<",\"ns_per_read\":"<<ns/iterations
        <<",\"accounted_calls\":"<<after[0]-before[0]
        <<",\"accounted_payload_bytes\":"<<after[1]-before[1]
        <<",\"beat512_bytes\":"<<after[2]-before[2]
        <<",\"tail_bytes\":"<<after[3]-before[3]
        <<",\"host_copy_bytes\":"<<after[4]-before[4]
        <<",\"baseline_bytes\":"<<after[6]-before[6]
        <<",\"journal_bytes\":"<<journal<<",\"initial_durable_commits\":"<<commits
        <<",\"timed_write_commits\":0,\"exact\":true}\n";
    }
  }
  return 0;
}catch(const std::exception& e){std::cerr<<"GPU_VRAM_BUS512_BENCHMARK_FAIL "<<e.what()<<'\n';return 1;}}
