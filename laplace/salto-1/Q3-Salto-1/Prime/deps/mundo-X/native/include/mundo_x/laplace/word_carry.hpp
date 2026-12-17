#pragma once

#include "mundo_x/laplace/law.hpp"

namespace mundo_x::laplace {

struct CarryWord {
  std::uint64_t value;
  bool carry;
};

// The same Add/Sub and unsigned comparison as the composer's bit-vector DAG.
// Compose two one-word transitions. A carry out of either transition is the
// carry (or borrow) into the next limb. Inputs are masked to the guest width.
template<bool Subtract>
inline CarryWord resolve_word_carry(std::uint64_t left, std::uint64_t right,
                                    bool incoming, unsigned bits) noexcept {
  constexpr auto operation = Subtract ? Op::Sub : Op::Add;
  const auto mask = low_mask(bits);
  left &= mask;
  right &= mask;
  const auto partial = compute(operation, bits, bits, bits, left, right, 0, 0);
  const auto result = compute(operation, bits, bits, bits, partial, incoming, 0, 0);
  return {result, Subtract ? (left < right || partial < unsigned(incoming))
                           : (partial < left || result < partial)};
}

}  // namespace mundo_x::laplace
