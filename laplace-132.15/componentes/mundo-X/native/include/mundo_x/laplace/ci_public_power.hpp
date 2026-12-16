#pragma once
#include "product.hpp"
#include <array>
#include <cstdint>

namespace mundo_x::laplace {
// Public e=65537 only. All values are already in Montgomery form. No
// remembered operands, private exponents, encodings or policy decisions.
// The director owns the order and emits the 18 exact intermediate residues.
struct CiPower65537 {
  using U=std::uint64_t;
  using Value=std::array<U,64>;
  using Chain=std::array<Value,18>;
  static bool less(const Value& a,const Value& b,unsigned n) noexcept {
    while(n) { --n;if(a[n]!=b[n])return a[n]<b[n]; }
    return false;
  }
  static bool compute(unsigned n,U e,U inverse,const Value& modulus,const Value& one,
                      const Value& x,Chain& out) noexcept {
    if((n!=32&&n!=48&&n!=64)||e!=65537||!(modulus[n-1]>>63)||
        modulus[0]*inverse!=UINT64_MAX||!less(x,modulus,n))return false;
    // Top bit set implies R mod m == R - m. Require the exact encoded unit.
    for(unsigned i=0;i<n;++i) {
      if(one[i]!=(i?~modulus[i]:U(0)-modulus[i]))return false;
    }
    for(unsigned i=n;i<64;++i)if(x[i]||modulus[i]||one[i])return false;
    out[0]=x; // multiplication by the verified identity
    const Value* y=&x;
    for(unsigned i=1;i<=16;++i) {
      if(!product(*y,*y,modulus,n,inverse,out[i]))return false;
      y=&out[i];
    }
    return product(out[0],*y,modulus,n,inverse,out[17]);
  }
 private:
  // Accumulate a 64-bit digit times one row, using the same portable
  // double-word engine in both the product and the reduction.
  static bool product(const Value& a,const Value& b,const Value& m,unsigned n,U inv,Value& dst) noexcept {
    std::array<U,130> w{};
    auto row=[&](unsigned i,U digit,const Value& src) {
      U carry=0;
      for(unsigned j=0;j<n;++j) {
        const auto z=resolve_product(digit,src[j]);
        U& v=w[i+j];
        const U t=z.low+v;
        v=t+carry;
        carry=z.high+U(t<z.low)+U(v<t);
      }
      for(unsigned j=i+n;carry&&j<=2*n;++j) {
        w[j]+=carry;carry=U(w[j]<carry);
      }
      return !carry;
    };
    for(unsigned i=0;i<n;++i)if(!row(i,a[i],b))return false;
    for(unsigned i=0;i<n;++i)if(!row(i,w[i]*inv,m)||w[i])return false;
    dst={};
    for(unsigned j=0;j<n;++j)dst[j]=w[n+j];
    if(w[2*n]||!less(dst,m,n)) {
      U borrow=0;
      for(unsigned j=0;j<n;++j) {
        U diff=dst[j]-m[j],z=diff-borrow;
        borrow=U(dst[j]<m[j]||diff<borrow);dst[j]=z;
      }
      if(w[2*n]!=borrow)return false;
    }
    return less(dst,m,n);
  }
};
} // namespace mundo_x::laplace
