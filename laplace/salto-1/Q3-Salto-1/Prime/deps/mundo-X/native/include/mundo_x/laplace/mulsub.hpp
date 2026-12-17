#pragma once

#include "native_arithmetic.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mundo_x::laplace {

struct MulSubStep {
  std::uint32_t result, carry, borrow, low;
  std::uint64_t difference;  // the guest's 64-bit RCX after both subtractions
};

// One guest iteration. q, m and carry are below 2^32, so q*m + carry < 2^64.
constexpr MulSubStep mulsub32_step(std::uint32_t a, std::uint32_t q, std::uint32_t m,
                                   std::uint32_t carry, std::uint32_t borrow) noexcept {
  const std::uint64_t product = std::uint64_t(q) * m + carry;
  const auto low = std::uint32_t(product);
  const std::uint64_t difference = std::uint64_t(a) - (borrow & 1U) - low;
  return {std::uint32_t(difference), std::uint32_t(product >> 32),
          std::uint32_t((difference >> 32) & 1U), low, difference};
}

struct MulSubChains {
  std::uint32_t carry, borrow;
};

struct MulSubRowResult {
  MulSubChains chains;         // carry and borrow after the last limb
  std::uint32_t low;           // lo32(q*M + carry) of the last limb (guest EAX)
  std::uint64_t difference;    // 64-bit difference of the last limb (guest RCX)
};

// A previously validated row in guest limb order. Preserve all values
// visible after its last iteration, including the intermediate difference.
inline MulSubRowResult resolve_mulsub32(std::uint32_t* a, const std::uint32_t* m,
                                       std::size_t count, std::uint32_t q, MulSubChains in) noexcept {
  if (!count) return {in,0,0};
  const auto v=native::subtract({a,m,count,q,in.carry},in.borrow);
  return {{v.carry,v.borrow},v.low,v.last};
}

// Accumulate q*M into A, including a correction by M when q=1. The last
// unsplit value is visible in the guest even after its carry was shifted.
inline std::uint64_t resolve_muladd32(std::uint32_t* a, const std::uint32_t* m,
                                      std::size_t count, std::uint32_t q, std::uint32_t carry) noexcept {
  return native::accumulate({a,m,count,q,carry});
}

}  // namespace mundo_x::laplace
