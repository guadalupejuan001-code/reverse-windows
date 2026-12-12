// Standalone oracle for the exact header compiled into Prime.
// Synthetic mappings exercise the transport, real CPUID is tested inside Linux.
#include "laplace_stream.hpp"
#include <cstring>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <vector>

using Byte=std::uint8_t;
using Bytes=std::vector<Byte>;
using Service=reverse_windows::LaplaceStream;
constexpr unsigned N=65536, magic=0x4c505831U;
unsigned checks;
void check(bool ok) { ++checks; if(!ok) throw std::runtime_error("check "+std::to_string(checks)); }
struct Ram {
  enum {EBX,EDX,ESI,EDI};
  std::uint64_t regs[4]{0,0,4096,2*N},cr3=0x1000;
  std::uint64_t blocked=~0ULL;
  Bytes bytes=Bytes(3*N+4096,0xda);
  unsigned stores=0;
  std::optional<std::uint64_t> laplace_user_page(std::uint64_t a,bool w) {
    if(a>=bytes.size() || a==blocked || (a&4095) || (w&&a<N)) return std::nullopt;
    return a;
  }
  bool try_read_ram_block(std::uint64_t a,Byte* p,unsigned n) {
    check(a+n<=bytes.size() && (a&4095)+n<=4096);
    std::memcpy(p,bytes.data()+a,n);
    return true;
  }
  bool try_write_ram_block(std::uint64_t a,const Byte* p,unsigned n) {
    check(a+n<=bytes.size() && n<=4096);
    std::memcpy(bytes.data()+a,p,n);
    ++stores;
    return true;
  }
};
Bytes transform(Service& service,Ram& ram,unsigned op,const Bytes& data,unsigned slice,bool error=false) {
  Bytes result;
  ram.regs[Ram::EBX]=0;
  for(std::size_t at=0;;) {
    auto n=std::min<std::size_t>(data.size()-at,slice);
    auto src=4096+(at%4096);
    ram.regs[Ram::EDX]=n;
    ram.regs[Ram::ESI]=src;
    std::copy_n(data.begin()+at,n,ram.bytes.data()+src);
    auto r=service.request(ram,op+(n?0:256));
    if(r[0]!=magic) {
      check(error && r[0]==4);
      return {};
    }
    check(r[2]<=n && r[3]<=N);
    result.insert(result.end(),ram.bytes.begin()+2*N,ram.bytes.begin()+2*N+r[3]);
    at+=r[2];
    ram.regs[Ram::EBX]=r[1];
    if(!r[1]) { check(at==data.size() && !error); return result; }
    check(r[2] || r[3]);
  }
}
int main() {
  Service s;
  Ram r;
  const auto hello=s.request(r,0);
  check(hello[0]==magic && hello[2]==N);
  r.regs[Ram::EDX]=N+1;
  check(s.request(r,1)[0]==1);
  r.regs[Ram::EDX]=1;
  r.blocked=2*N+15*4096;
  check(s.request(r,1)[0]==2 && !r.stores);
  r.blocked=4096;
  check(s.request(r,1)[0]==2 && !r.stores);
  r.blocked=~0ULL;
  r.regs[Ram::ESI]=2*N;
  check(s.request(r,1)[0]==1 && !r.stores);
  r.regs[Ram::ESI]=~0ULL;
  check(s.request(r,1)[0]==2 && !r.stores);
  r.regs[Ram::ESI]=4096;
  auto start=s.request(r,1);
  check(start[0]==magic && start[1]);
  r.regs[Ram::EBX]=start[1];
  r.cr3=0x5000;
  check(s.request(r,1)[0]==3);
  r.cr3=0x1000;
  check(s.request(r,2)[0]==3);
  r.regs[Ram::EDX]=0;
  check(s.request(r,257)[0]==magic);
  check(s.request(r,257)[0]==3);
  std::mt19937 rnd(20261212);
  unsigned cases=0;
  for(unsigned n:{0U,1U,4095U,4096U,4097U,N-1,N,N+1,N*8,1024U*1024+3}) {
    for(unsigned pattern=0;pattern<3;++pattern) {
      Bytes data(n);
      for(unsigned i=0;i<n;++i) data[i]=pattern==0 ? 0 : pattern==1 ? i%31 : Byte(rnd());
      for(unsigned slice:{8191U,N}) {
        auto encoded=transform(s,r,1,data,slice);
        check(transform(s,r,2,encoded,slice)==data);
        // A gzip member may end in the middle of a block.
        auto twice=encoded;
        twice.insert(twice.end(),encoded.begin(),encoded.end());
        auto out=transform(s,r,2,twice,slice);
        check(out.size()==2*n && std::equal(data.begin(),data.end(),out.begin()) &&
              std::equal(data.begin(),data.end(),out.begin()+n));
        encoded[encoded.size()-8]^=1; // CRC
        transform(s,r,2,encoded,slice,true);
        encoded.resize(encoded.size()-8);
        transform(s,r,2,encoded,slice,true);
        ++cases;
      }
    }
  }
  transform(s,r,2,{},N,true);
  check(std::all_of(r.bytes.begin()+3*N,r.bytes.end(),[](Byte b){return b==0xda;}));
  std::cout<<"LAPLACE_STREAM_PASS cases="<<cases<<" checks="<<checks<<"\n";
  s.diagnostic(std::cout);std::cout<<"\n";
}
