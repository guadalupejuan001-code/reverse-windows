#pragma once
#include "mulsub.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

namespace mundo_x::laplace {

// For public verification only. Variable time. The type fixes the exponent,
// width, and representation. There is no API for a private exponent, a
// digest or a verification decision. A session belongs to one caller.
class PublicPower65537 {
 public:
  using U32 = std::uint32_t;
  using U64 = std::uint64_t;
  using Integer = std::array<U32,64>;
  static constexpr unsigned capacity = 8;
  enum class Path { Invalid, Identity, Computed, Reused };
  struct Image {
    Integer penultimate{}, residue{};
    // Witness for the final modular multiplication and its scratch registers.
    U64 difference{};
    U32 carry{}, borrow{}, old_word{}, high{};
    unsigned rows{}, corrected{}, additions{};
    bool last_subtracted{}, last_corrected{};
  };
  // Only the director sees the exponent, selects transitions and manages
  // reuse. Orders count actual host operations, never retired guest work.
  struct Orders {
    unsigned squares{}, products{}, identities{}, shared_squares{};
    unsigned reductions{}, subtractions{}, corrections{};
  };
  struct Result {
    Image value{};
    Path path = Path::Invalid;
    unsigned modular_products = 0;
    Orders orders{};
  };

  static bool valid(const Integer& s, const Integer& n) noexcept {
    return (n.front() & 1) && (n.back() >> 31) &&
      std::lexicographical_compare(s.rbegin(),s.rend(),n.rbegin(),n.rend());
  }

  Result resolve(const Integer& s, const Integer& n) noexcept {
    if (!valid(s,n)) return {};
    Result r;
    if (s.front() <= 1 && std::all_of(s.begin()+1,s.end(),[](U32 x){return x==0;})) {
      r.value.penultimate = r.value.residue = s;
      r.value.difference = n.back();
      r.orders.identities=17;
      r.path = Path::Identity;
      return r;
    }
    for (unsigned k=0; k<size_; ++k) {
      const auto& slot = slots_[k];
      if (slot.signature == s && slot.modulus == n) {
        r.value = slot.value;
        r.path = Path::Reused;
        return r;
      }
    }
    // For e=65537 the chain after the first square only depends on
    // (s^2 mod n,n). In particular s and n-s have the same 15 inner
    // squares, but different first and last reductions and witnesses.
    Integer a=s;
    Tail tail{};
    for (unsigned i=0; i<16; ++i) {
      if (i && small(a)) {
        // Squaring a fixed point 0 or 1 cannot generate a quotient row.
        // Its temporary registers are overwritten by the final product.
        r.orders.identities+=16-i;
        break;
      }
      native::Scratch t{};
      native::square({t,a});
      ++r.orders.squares;
      if (!reduce(t,n,r)) return {};
      a=r.value.residue;
      if (!i) {
        tail={a,r.value.rows,r.value.corrected,r.value.additions};
        for (unsigned k=0;k<size_;++k) {
          const auto& prev=slots_[k];
          if (prev.modulus!=n || prev.tail.square!=a) continue;
          a=prev.value.penultimate;
          r.value.rows+=prev.tail.rows;
          r.value.corrected+=prev.tail.corrected;
          r.value.additions+=prev.tail.additions;
          r.orders.shared_squares=15;
          break;
        }
        if (r.orders.shared_squares) break;
      }
    }
    // Retired guest counts include rows on skipped squares. Native kernel
    // counters do not. Preserve only the subtotal for squares 2 through 16.
    tail.rows=r.value.rows-tail.rows;
    tail.corrected=r.value.corrected-tail.corrected;
    tail.additions=r.value.additions-tail.additions;
    r.value.penultimate=a;
    native::Scratch t{};
    if (small(a)) {
      if (a.front()) std::copy(s.begin(),s.end(),t.begin());
      ++r.orders.identities;
      // Even 1*s may require a subtraction and add-back in the guest if
      // the leading digits of s and the modulus are equal. Keep the witness.
    } else {
      r.value.old_word=native::product({t,a,s});
      ++r.orders.products;
    }
    if (!reduce(t,n,r)) return {};
    r.modular_products=r.orders.squares+r.orders.products;
    r.path = Path::Computed;
    slots_[next_] = {s,n,r.value,tail};
    next_ = (next_ + 1) % capacity;
    if (size_ < capacity) ++size_;
    return r;
  }

  void clear() noexcept { next_=size_=0; }

 private:
  struct Tail { Integer square; unsigned rows,corrected,additions; };
  struct Slot { Integer signature, modulus; Image value; Tail tail; };
  static bool small(const Integer& a) noexcept {
    return a.front()<=1 && std::all_of(a.begin()+1,a.end(),[](U32 w){return !w;});
  }
  std::array<Slot,capacity> slots_{};
  unsigned next_{}, size_{};

  // Quotients and corrections are selected here. The native workers cannot
  // decide whether to advance, reuse, or accept an input.
  static bool reduce(native::Scratch& t,const Integer& n,Result& r) noexcept {
    auto& v=r.value;
    ++r.orders.reductions;
    v.last_subtracted = v.last_corrected = false;
    v.high = v.carry = v.borrow = 0;
    for (int i=64; i>=0; --i) {
      auto* w=t.data()+i;
      const U64 lead=(U64(w[64])<<32)|w[63];
      v.difference=n.back();
      if (lead < n.back()) continue;
      const U32 q=U32(std::min<U64>(lead/n.back(),UINT32_MAX));
      auto row=resolve_mulsub32(w,n.data(),64,q,{0,0});
      ++v.rows; ++r.orders.subtractions;
      v.carry=row.chains.carry;
      v.borrow=row.chains.borrow;
      v.difference=row.difference;
      v.last_subtracted=true;
      std::int64_t top=std::int64_t(w[64])-v.carry-v.borrow;
      v.last_corrected=top<0;
      if (top<0) ++v.corrected;
      // The normalized divisor bounds the overshoot to two. Decline a
      // transition outside the proof instead of accepting a partial residue.
      for (unsigned j=0; top<0; ++j) {
        if (j>=2) return false;
        v.difference=U64(w[63])+n.back();
        top+=std::int64_t(resolve_muladd32(w,n.data(),64,1,0)>>32);
        ++v.additions; ++r.orders.corrections;
      }
      if (top!=0) return false;
      v.high=w[64]=U32(top);
    }
    std::copy_n(t.begin(),64,v.residue.begin());
    return valid(v.residue,n);
  }
};
} // namespace mundo_x::laplace
