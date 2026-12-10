#include "laplace_family_diagnostic.hpp"
#include "laplace_crypto_probe.hpp"
#include <iostream>

namespace fd = reverse_windows::family_diagnostic;
using namespace reverse_windows::laplace_probe;
using F=fd::Family;
int main() {
  try {
    auto m=guest(); auto& c=m->cpu;
    const auto start=c.scalar_families(), floor=c.scalar_law_minimum(); const auto bins=c.interpreted_opcodes();
    const auto maps=c.retired_escapes(); const auto count=c.instructions;
    c.regs[4]=0x1a000; c.regs[5]=c.regs[4]; c.regs[6]=0x18200; c.regs[7]=0x18000;
    c.regs[2]=0x80;
    unsigned cases=0;
    std::cerr << "bytes,codigo,delta_retirado\n";
    auto take=[&](F f,std::initializer_list<std::uint8_t> bytes) {
      const auto before=c.scalar_families();
      try { instruction(c,bytes); } catch (...) {
        std::cerr<<"case "<<cases+1<<" bytes";
        for(auto b:bytes) std::cerr<<" "<<std::hex<<unsigned(b);
        std::cerr<<" at "<<std::hex<<c.eip<<" fault "<<(c.fault?c.fault->reason:"none")<<'\n';throw;
      }
      for (unsigned i=0;i<before.size();++i)
        require(c.scalar_families()[i]==before[i]+(i==unsigned(f)),"retirement taxonomy mismatch");
      constexpr char hex[] = "0123456789abcdef";
      for (auto b : bytes) std::cerr << hex[b >> 4] << hex[b & 15];
      std::cerr << ',' << fd::names[unsigned(f)] << ",1\n";
      ++cases;
    };
    take(F::Arithmetic,{0x11,0xc1}); take(F::Logic,{0x83,0xe0,7}); take(F::Arithmetic,{0x83,0xc0,7});
    take(F::Bits,{0xd1,0xc0});take(F::Registers,{0x90});
    for (unsigned n=0x91; n<=0x97; ++n) {
      const auto op=static_cast<std::uint8_t>(n);
      take(F::Registers,{op});take(F::Registers,{op});
    }
    take(F::Registers,{0x98});take(F::Registers,{0x99});take(F::Registers,{0x48,0x63,0xc0});
    take(F::X87,{0xd9,0xd0});take(F::Simd,{0x66,0x0f,0xef,0xdb});take(F::Control,{0x74,0});
    take(F::Stack,{0xc8,0x10,0,0});take(F::Stack,{0xc9});take(F::Stack,{0x50});take(F::Stack,{0x8f,0xc1});
    take(F::Flags,{0x9e});take(F::Flags,{0x9f});take(F::Strings,{0xa4});
    take(F::Crypto,{0x66,0x0f,0x38,0xdc,0xc1});take(F::Crypto,{0x0f,0x38,0xcb,0xc1});
    take(F::Crypto,{0x66,0x0f,0x3a,0x44,0xc1,0});take(F::Crypto,{0x0f,0x3a,0xcc,0xc1,0});
    take(F::Arithmetic,{0x66,0x0f,0x38,0xf6,0xc1});
    c.regs[2]=0x80;
    // Deterministic byte/word/dword I/O fixture for the canonical string port instructions.
    c.in_hook=[](std::uint16_t port,unsigned)->std::optional<std::uint32_t> {
      return port==0x80 ? std::optional<std::uint32_t>{0x11223344U} : std::nullopt;
    };
    c.out_hook=[](std::uint16_t port,unsigned,std::uint32_t){return port==0x80;};
    take(F::Privilege,{0x6c});take(F::Privilege,{0x6d});take(F::Privilege,{0x6e});take(F::Privilege,{0x6f});
    take(F::Atomic,{0x86,0xc1});take(F::Atomic,{0x87,0xc1});
    take(F::Atomic,{0x0f,0xb0,0xd9});take(F::Atomic,{0x0f,0xb1,0xd9});
    take(F::Atomic,{0x0f,0xc0,0xd9});take(F::Atomic,{0x0f,0xc1,0xd9});
    c.regs[7]=0x18000;take(F::Atomic,{0x0f,0xc7,0x0f});take(F::Atomic,{0x48,0x0f,0xc7,0x0f});
    take(F::Atomic,{0x0f,0xae,0xe8});take(F::Atomic,{0x0f,0xae,0xf0});take(F::Atomic,{0x0f,0xae,0xf8});
    take(F::Modes,{0x8c,0xd8});take(F::Modes,{0x8e,0xd8});
    c.regs[7]=0x18000;
    take(F::Cache,{0x0f,0x0d,0x0f});take(F::Cache,{0x0f,0x18,0x07});take(F::Cache,{0x0f,0xae,0x3f});
    fd::Snapshot snap;snap.has_instruction_detail=true;snap.android_laplace_arithmetic=true;
    snap.retired=c.instructions-count;
    for(unsigned i=0;i<fd::cpu::size;++i) {
      snap.scalar[i]=c.scalar_families()[i]-start[i];
      snap.scalar_minimum[i]=c.scalar_law_minimum()[i]-floor[i];
      if (i<unsigned(F::Unknown)) require(snap.scalar[i]>0,"CPU family absent");
    }
    for(unsigned i=0;i<512;++i)snap.bins[i]=c.interpreted_opcodes()[i]-bins[i];
    for(unsigned k=0;k<2;++k)for(unsigned i=0;i<256;++i)snap.escapes.bins[k][i]=c.retired_escapes().bins[k][i]-maps.bins[k][i];
    require(cases==snap.retired,"coverage mismatch");
    snap.write(std::cout);std::cout<<'\n';return 0;
  } catch (const std::exception& err) { std::cerr<<err.what()<<'\n';return 1; }
}
