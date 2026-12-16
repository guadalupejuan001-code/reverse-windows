#pragma once
#include "mundo_x/laplace/ci_montgomery.hpp"
#include "x86_sha256_compress.hpp"

// Instruction boundaries in two text pages, observed in the 19041 guest.
// No caller, return address, guest binary or signature is installed by this code.
namespace cosmic_pc::ci_power {
using U=std::uint64_t;
inline constexpr unsigned cost=29;
inline constexpr std::uint16_t off[4][9]={
 {0x54af,0x5557,0x5602,0x56ad,0x5758,0x5803,0x58ae,0x5959,0x5a04},
 {0x5d6b,0x5e13,0x5ebe,0x5f69,0x6014,0x60bf,0x616a,0x6215,0x62c0},
 {0x6569,0x660b,0x66ae,0x6751,0x67f4,0x6897,0x693a,0x69dd,0x6a80},
 {0x6a95,0x6b3d,0x6be8,0x6c93,0x6d3e,0x6de9,0x6e94,0x6f3f,0x6fea}
};
inline constexpr unsigned tri_ip[]={0x5ad4,0x5b72,0x5c1e,0x5cba,0x5d59};
inline constexpr unsigned diag_ip[]={0x634c,0x63b7,0x6419,0x647b,0x64dd};
inline constexpr unsigned tri_cost[]={30,30,27,28},diag_cost[]={22,20,20,20};
inline constexpr unsigned min_cost=20;
inline unsigned unit(unsigned tag) noexcept {
  return tag<=32?cost:tag<=36?tri_cost[tag-33]:diag_cost[tag-37];
}
inline constexpr auto hints=[]() constexpr {
  std::array<std::uint8_t,8192> v{};
  for (unsigned k=0;k<4;++k)
    for (unsigned j=0;j<8;++j) v[off[k][j]-0x5000]=std::uint8_t(1+k*8+j);
  for(unsigned i=0;i<4;++i) {
    v[tri_ip[i]-0x5000]=std::uint8_t(33+i);
    v[diag_ip[i]-0x5000]=std::uint8_t(37+i);
  }
  return v;
}();
inline unsigned hint(U rip) noexcept {
  const unsigned index=unsigned(rip&0xffff)-0x5000U;
  return index<hints.size()?hints[index]:0;
}
inline constexpr sha256_loop::State expected[2]={
 {0x509ab2ac,0x5ca8413e,0x68ee062d,0xa3d19ee3,0xb6d17c8f,0x820854e9,0xb713fc3b,0xbb385836},
 {0x54b6032d,0xa3814aa4,0xcffa1c7a,0xb69675da,0x9150b93c,0xfbd2991b,0x18e2176b,0x20a8fe72}
};
inline sha256_loop::State digest(const std::uint8_t* page) noexcept {
  using namespace sha256_loop;
  State h{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  Schedule w;const auto compress=native_compressor();
  std::array<std::uint8_t,64> pad{};pad[0]=0x80;pad[62]=0x80;
  for(unsigned i=0;i<=64;++i) {
    auto z=compress(h,i==64?pad.data():page+64*i,sha256_constants,w);
    for(unsigned j=0;j<8;++j)h[j]+=z[j];
  }
  return h;
}
} // namespace cosmic_pc::ci_power
