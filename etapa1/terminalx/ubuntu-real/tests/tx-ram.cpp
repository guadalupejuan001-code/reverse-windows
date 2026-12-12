// Prueba independiente de la QRAM de la placa. Evita los huecos de PCI, vídeo
// y APIC y usa offsets iguales para revelar un posible truncado a 32 bits.
#include "android_boot_session.hpp"
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

using Session=reverse_windows::AndroidBootSession;
using Fabric=cosmic_pc::MemoryFabric;
constexpr std::uint64_t GiB=1ULL<<30, MiB=1ULL<<20;
static_assert(Fabric::kUsesStateRam && Fabric::kRamBusBits==512);
static_assert(Session::kPrimeRamBytes==64*GiB);
using Page=std::array<std::uint8_t,4096>;

static void need(bool ok, const char* message) {
  if(!ok) throw std::runtime_error(message);
}
static Page pattern(std::uint64_t addr) {
  Page buf{};
  std::uint64_t x=(addr>>12)^0x9e3779b97f4a7c15ULL;
  for(auto& v:buf) {
    x^=x<<13; x^=x>>7; x^=x<<17;
    v=static_cast<std::uint8_t>(x>>24);
  }
  return buf;
}
int main() try {
  auto cfg=Session::terminal_ram_profile(4*GiB,512*MiB,false);
  for(unsigned i: {1,2,3,4,6,8,16}) {
    auto p=Session::terminal_ram_profile(i*GiB,256*MiB,false);
    need(p.physical_bytes==cfg.physical_bytes && p.ram_seed==0 &&
         p.ram_rule_mode==Session::RamRuleMode::Seeded && p.backing_bytes<i*GiB,"profile");
  }
  need(cfg.physical_bytes==cosmic_pc::PcMachine::high_ram_address_space(64*GiB,true),"holes");
  Fabric mem(cfg.physical_bytes,32*MiB);
  mem.configure_seeded_field(cfg.ram_seed,reverse_windows::kRamSeedZeroPrefixBytes,true);
  std::vector<std::uint64_t> addr;
  for(unsigned i=0;i<64;i++)
    for(unsigned j=0;j<16;j++)
      addr.push_back(i*GiB+(256+j*16)*MiB);
  addr.push_back(4*GiB);
  addr.push_back(64*GiB-4096);
  addr.push_back(cfg.physical_bytes-4096);
  for (auto a:addr) {
    auto val=pattern(a);
    mem.write_block(a,val.data(),val.size());
  }
  for(auto i=addr.rbegin();i!=addr.rend();++i) {
    Page read{};
    mem.read_block(*i,read.data(),read.size());
    need(read==pattern(*i),"address alias or readback");
  }
  // Un cambio en un solo GiB debe dejar intactos los 63 con el mismo offset.
  mem.fill(addr[16*4],0,4096);
  for(auto a:addr) {
    Page read{};
    mem.read_block(a,read.data(),read.size());
    need(read==(a==addr[16*4]?Page{}:pattern(a)),"zero alias");
  }
  std::cout<<"TX_RAM_PASS profiles=7 usable="<<Session::kPrimeRamBytes
           <<" physical_map="<<cfg.physical_bytes<<" seed="<<cfg.ram_seed
           <<" pages="<<addr.size()<<" unique_bytes="<<addr.size()*4096
           <<" last_byte="<<addr.back()+4095<<" bus="<<Fabric::kRamBusBits<<"\n";
  return 0;
} catch(const std::exception& e) {
  std::cerr<<"TX_RAM_FAIL "<<e.what()<<"\n"; return 1;
}
