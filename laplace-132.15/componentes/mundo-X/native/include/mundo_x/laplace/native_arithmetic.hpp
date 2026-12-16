#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Private, validated RAM snapshots only. These kernels have no access to the
// VM, loop bounds in a guest register, key policy, program counter or verdict.
// The caller chooses the operation, inputs and exact extent of each order.
namespace mundo_x::laplace::native {
using W = std::uint32_t;
using U = std::uint64_t;
struct Row {
  W* dst;
  const W* src;
  std::size_t count;
  W factor, carry;
};
// Each chunk is captured before publication. Reversing the whole byte
// range is exactly a descending word traversal with BSWAP on every word.
struct ReverseBytes { std::uint8_t* dst; const std::uint8_t* src; unsigned bytes; };
inline void reverse(const ReverseBytes& o) noexcept {
  for (unsigned i=0;i<o.bytes;++i) o.dst[i]=o.src[o.bytes-1-i];
}
struct Difference { W carry, borrow, low; U last; };
using Number = std::array<W,64>;
using Scratch = std::array<W,129>;
struct Square { Scratch& out; const Number& a; };
struct Product { Scratch& out; const Number& a; const Number& b; };

#if defined(__SIZEOF_INT128__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && !defined(MUNDO_X_LAPLACE_PORTABLE_WORDS)
inline constexpr bool packed = true;
using Wide = unsigned __int128;
inline U load(const W* p) noexcept { U x; std::memcpy(&x,p,8); return x; }
inline void store(W* p,U x) noexcept { std::memcpy(p,&x,8); }
#else
inline constexpr bool packed = false;
#endif

// A 96-bit accumulator suffices for u64*u32+u64+u32. The top 64 bits
// starting at bit 32 retain the full final unsplit 32-bit addition.
inline U accumulate(const Row& o) noexcept {
  U last = U(o.carry)<<32;
  std::size_t i=0;
#if defined(__SIZEOF_INT128__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && !defined(MUNDO_X_LAPLACE_PORTABLE_WORDS)
  for (; i+1<o.count; i+=2) {
    const Wide t=Wide(load(o.src+i))*o.factor + load(o.dst+i) + (last>>32);
    store(o.dst+i,U(t));
    last=U(t>>32);
  }
#endif
  if constexpr(packed) { if (i==o.count) return last; }
  for (; i<o.count; ++i) {
    last=U(o.src[i])*o.factor + o.dst[i] + (last>>32);
    o.dst[i]=W(last);
  }
  return last;
}

// The two carry chains remain independent. At a pair boundary the signed
// mathematical difference of the last word is in [-2^32,2^32-1]. Its upper
// 32 bits are therefore all borrow bits, including at the lower endpoint.
inline Difference subtract(const Row& o,W incoming) noexcept {
  W carry=o.carry, borrow=incoming&1U, low=0;
  U last=0;
  std::size_t i=0;
#if defined(__SIZEOF_INT128__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && !defined(MUNDO_X_LAPLACE_PORTABLE_WORDS)
  if (o.count>=2) {
    Wide p=0,d=0;
    for (; i+1<o.count; i+=2) {
      p=Wide(load(o.src+i))*o.factor+carry;
      d=Wide(load(o.dst+i))-U(p)-borrow;
      store(o.dst+i,U(d));
      carry=W(p>>64);
      borrow=W(d>>64)&1U;
    }
    low=W(p>>32);
    last=U(W(d>>32))-(U(borrow)<<32);
  }
#endif
  for (; i<o.count; ++i) {
    const U p=U(o.src[i])*o.factor+carry;
    low=W(p); carry=W(p>>32);
    last=U(o.dst[i])-low-borrow;
    borrow=W(last>>32)&1U;
    o.dst[i]=W(last);
  }
  return {carry,borrow,low,last};
}

// The director supplies zeroed 129-word scratch for both products. Preserve
// the OLD penultimate column of the last x86 row for its architectural EDI.
inline W product(const Product& o) noexcept {
  auto* t=o.out.data();
  unsigned start=0;
#if defined(__SIZEOF_INT128__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && !defined(MUNDO_X_LAPLACE_PORTABLE_WORDS)
  for (unsigned i=0;i<62;i+=2) {
    const U x=load(o.a.data()+i);
    U carry=0;
    for (unsigned j=0;j<64;j+=2) {
      const Wide p=Wide(x)*load(o.b.data()+j)+load(t+i+j)+carry;
      store(t+i+j,U(p)); carry=U(p>>64);
    }
    store(t+i+64,carry);
  }
  start=62;
#endif
  W old=0;
  for (unsigned i=start;i<64;++i) {
    if (i==63) old=t[126];
    t[i+64]=W(accumulate({t+i,o.b.data(),64,o.a[i],0})>>32);
  }
  return old;
}

// One triangle of the product, then 2*triangle + diagonal. A 32-word
// radix-2^64 square needs 496 off-diagonal and 32 diagonal multiplications.
// Only used on nonterminal squares. Their transient register values are dead.
inline void square(const Square& o) noexcept {
#if defined(__SIZEOF_INT128__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && !defined(MUNDO_X_LAPLACE_PORTABLE_WORDS)
  std::array<U,32> x;
  std::array<U,64> t{};
  std::memcpy(x.data(),o.a.data(),256);
  for (unsigned i=0;i<31;++i) {
    U carry=0;
    for (unsigned j=i+1;j<32;++j) {
      const Wide p=Wide(x[i])*x[j]+t[i+j]+carry;
      t[i+j]=U(p);carry=U(p>>64);
    }
    t[i+32]=carry;
  }
  U carry=0;
  for (unsigned i=0;i<32;++i) {
    const Wide d=Wide(x[i])*x[i];
    const Wide lo=(Wide(t[2*i])<<1)+U(d)+carry;
    const Wide hi=(Wide(t[2*i+1])<<1)+(d>>64)+(lo>>64);
    t[2*i]=U(lo); t[2*i+1]=U(hi); carry=U(hi>>64);
  }
  std::memcpy(o.out.data(),t.data(),512);
#else
  (void)product({o.out,o.a,o.a});
#endif
}
} // namespace mundo_x::laplace::native
