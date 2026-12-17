#include "pcie_endpoint.hpp"
#include <array>
#include <iostream>
#include <sstream>
#include <stdexcept>

using reverse_windows::PcieEndpoint;
namespace {
std::uint64_t checks = 0;
void require(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
void exercise(unsigned width) {
  PcieEndpoint endpoint(width);
  constexpr auto cap = PcieEndpoint::capability_offset;
  require(endpoint.config_read(cap, 4) == 0x00920010 && PcieEndpoint::capability_header == 0x00920010,
          "integrated endpoint v2 header");
  require(((endpoint.config_read(cap + 2, 2) >> 4) & 15U) == 9, "a function on the root complex is type 9");
  require(endpoint.config_read(cap + 4, 4) == 0x8002, "512-byte payload and role-based error reporting");
  require(endpoint.config_read(cap + 0x0c, 4) == (5U | width << 4), "Gen5 link capability");
  require(endpoint.config_read(cap + 0x12, 2) == (5U | width << 4), "fixed negotiated link");
  require(endpoint.config_read(cap + 0x2c, 4) == 0x3e, "supported speeds");
  require(endpoint.config_read(cap + 0x30, 2) == 5, "fixed target speed");
  require(!endpoint.handles(0x7f, 1) && !endpoint.handles(0xb4, 1) && !endpoint.handles(0x83, 2), "bounds");
  for (unsigned mps = 0; mps <= 2; ++mps) for (unsigned mrrs = 0; mrrs <= 5; ++mrrs) {
    require(endpoint.config_write(cap + 8, 1, mps << 5), "MPS byte write");
    require(endpoint.config_write(cap + 9, 1, mrrs << 4), "MRRS byte write");
    require(endpoint.mps_bytes() == (128U << mps) && endpoint.mrrs_bytes() == (128U << mrrs), "control value");
    for (const auto address : std::array<std::uint64_t, 8>{0,1,63,127,511,4095,4096,UINT64_MAX-8191}) {
      for (const auto bytes : std::array<std::uint64_t, 10>{0,1,3,63,64,127,128,511,4096,8192}) {
        for (auto direction : {PcieEndpoint::Direction::Read, PcieEndpoint::Direction::Write}) {
          const auto p = direction == PcieEndpoint::Direction::Read ? endpoint.plan_read(address,bytes) : endpoint.plan_write(address,bytes);
          require(p.valid, "representable plan rejected");
          std::uint64_t seen=0, packets=0, completions=0, expected=address;
          const auto limit = direction == PcieEndpoint::Direction::Read ? endpoint.mrrs_bytes() : endpoint.mps_bytes();
          require(endpoint.visit_requests(p,[&](std::uint64_t at,std::size_t count){
            require(at==expected && count && count<=limit,"packet byte order and size");
            require((at&4095)+count<=4096,"packet crosses 4KiB");
            require(((at&3)+count+3)/4*4<=limit,"unaligned TLP DWORD length exceeds limit");
            if(direction==PcieEndpoint::Direction::Read){
              auto cursor=at;auto left=count;
              while(left){const auto n=std::min<std::size_t>(left,endpoint.mps_bytes()-(cursor%endpoint.mps_bytes()));
                ++completions;left-=n;if(left)cursor+=n;}
            }
            seen+=count; ++packets; if(seen<bytes)expected+=count;return true;
          }),"visit valid plan");
          require(seen==bytes && packets==p.requests,"O(1) and enumerated plan disagree");
          if (direction==PcieEndpoint::Direction::Read) {
            require(p.completions==completions,"completions differ from per-request reference");
            require(endpoint.record_read(p),"successful read accounting");
          } else require(endpoint.record_write(p),"successful write accounting");
        }
      }
    }
  }
  const auto old = endpoint.config_read(cap+8,2);
  endpoint.config_write(cap+8,2,0x70e0);
  require(endpoint.config_read(cap+8,2)==old,"reserved MPS/MRRS changed state");
  endpoint.config_write(cap+8,4,0xffff00e0);
  require((endpoint.config_read(cap+8,2)&0xe0)==(old&0xe0),"invalid MPS was accepted");
  require(endpoint.config_read(cap+0x0a,2)==0,"unsupported status bits became writable");
  const auto stale = endpoint.plan_read(1,4096);
  endpoint.config_write(cap+8,2,0x20);
  require(!endpoint.record_read(stale),"stale plan counted");
  const auto p = endpoint.plan_read(1,4096);
  auto forged=p; ++forged.requests;
  require(!endpoint.record_read(forged)&&!endpoint.record_write(p),"malformed plan counted");
  require(!endpoint.plan_read(UINT64_MAX,2).valid,"overflow read plan");
  require(endpoint.plan_write(UINT64_MAX,1).valid,"last byte rejected");
  endpoint.config_write(cap+0x30,1,1);
  require(endpoint.config_read(cap+0x30,1)==5 && endpoint.stats().fixed_link_writes==1,"fake link retraining");
  for (const auto reg : {0U,4U,0x0cU,0x10U,0x14U,0x18U,0x20U,0x24U,0x28U,0x2cU}) {
    const auto before=endpoint.config_read(cap+reg,4);
    endpoint.config_write(cap+reg,4,UINT32_MAX);
    require(endpoint.config_read(cap+reg,4)==before,"read-only capability changed");
  }
  std::ostringstream json; endpoint.write_json(json);
  require(json.str().find("\"physical_bandwidth_claimed\":false")!=std::string::npos,"missing model boundary");
  endpoint.reset();
  require(endpoint.mps_bytes()==128&&endpoint.mrrs_bytes()==512&&endpoint.stats().read_bytes==0,"fundamental reset");
}
}
int main(){try{exercise(4);exercise(16);std::cout<<"PCIE_ENDPOINT_PASS checks="<<checks<<'\n';return 0;}
catch(const std::exception& e){std::cerr<<"PCIE_ENDPOINT_FAIL "<<e.what()<<'\n';return 1;}}
