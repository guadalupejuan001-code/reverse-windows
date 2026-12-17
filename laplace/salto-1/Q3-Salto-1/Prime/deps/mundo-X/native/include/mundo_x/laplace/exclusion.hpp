#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace mundo_x::laplace {
// A quantified negative fact about fields of a strided sequence. The
// observed interval contains no gaps. A set bit never proves membership.
// No bytes or pointers into RAM survive a grant. The caller revalidates
// access rights, bus address and the fabric's write token every time.
template<unsigned Stride, unsigned Field, unsigned Slots=512>
class Exclusion {
  using U=std::uint64_t;
  static_assert(Stride >= Field+8 && Stride<=4096 && Slots && !(Slots&(Slots-1)));
 public:
  // A 512-bit over-approximation of all eight-byte fields in [first,end).
  struct Summary {
    U page=0, token=0;
    unsigned first=0,end=0;
    std::array<U,8> filter{};
    static U permute(U x) noexcept {
      x^=x>>30; x*=0xbf58476d1ce4e5b9ULL;
      x^=x>>27; x*=0x94d049bb133111ebULL;
      return x^(x>>31);
    }
    bool excludes(U key,unsigned from,unsigned count) const noexcept {
      if (!token || !count || from<first || from>=end ||
          (from-first)%Stride || count>(end-from)/Stride) return false;
      auto h=permute(key);
      return !(filter[(h>>6)&7]&(U(1)<<(h&63))) ||
             !(filter[(h>>15)&7]&(U(1)<<((h>>9)&63)));
    }
    void observe(unsigned offset,U field) noexcept {
      if (!token || offset>4096-Stride) return;
      if (!end || offset>end || (offset<first && first-offset>Stride) ||
          offset%Stride!=first%Stride) {
        first=offset;end=offset;filter.fill(0);
      }
      // The new interval overlaps or abuts the previous one.
      first=std::min(first,offset);
      end=std::max(end,offset+Stride);
      auto h=permute(field);
      filter[(h>>6)&7]|=U(1)<<(h&63);
      filter[(h>>15)&7]|=U(1)<<((h>>9)&63);
    }
  };
  Summary* select(U physical,U token) noexcept {
    if(!token)return nullptr;
    const U p=physical>>12;
    auto& slot=table[(p^(p>>9)^(p>>18))&(Slots-1)];
    if(slot.page!=p || slot.token!=token) {
      slot={};
      slot.page=p;slot.token=token;
    }
    return &slot;
  }
  // The original loop compares the next pointer AFTER testing one entry.
  static unsigned reachable(U cursor,U end,unsigned grant) noexcept {
    if(!grant)return 0;
    if(end<=cursor)return 1;
    return unsigned(std::min<U>(grant,1+(end-1-cursor)/Stride));
  }
 private:
  std::array<Summary,Slots> table{};
};
}
