#pragma once
#include "algebra.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

namespace mundo_x::laplace {

// One column per machine state. The homogeneous coefficient for row i
// need not agree: each lane can have different invariant source registers.
// Only the linear part A comes from the common law. Never share a result
// based on a PC, a digest or a prediction.
struct AffineLanes {
  using Word = std::uint64_t;
  static constexpr unsigned width = 16;
  using Row = std::array<Word, width>;
  using Columns = std::array<Row, Affine::kMax>;
  Columns x, delta;
  std::array<unsigned, width> rounds{};
  unsigned squares = 0, independent_squares = 0, levels = 0;
  std::uint32_t mask = 0;

  // At bit k, f_j^(2^k)(x) = A_k x + delta_j. Compose only selected
  // columns. Double A_k once for the whole layer, and transport each
  // remaining column's own offset by (I + A_k). Arithmetic wraps mod 2^64.
  // The plan applies the proved narrower widths at publication.
  bool project(Affine& a, unsigned count) noexcept {
    if (count < 2 || count > width || !a.n || a.n > Affine::kMax) return false;
    for (unsigned j = 0; j < count; ++j) if (!rounds[j]) return false;
    squares = independent_squares = levels = mask = 0;
    auto left = rounds;
    for (unsigned j = 0; j < count; ++j) {
      --left[j];  // the architecture owns the last round
      if (left[j]) {
        mask |= 1u << j;
        independent_squares += 31u - unsigned(__builtin_clz(left[j]));
      }
    }
    Columns next, shift;
    for (unsigned active = mask; active;) {
      ++levels;
      unsigned selected = 0, later = 0;
      for (unsigned m = active; m; m &= m - 1) {
        const unsigned j = unsigned(__builtin_ctz(m));
        if (left[j] & 1U) selected |= 1u << j;
        left[j] >>= 1;
        if (left[j]) later |= 1u << j;
      }
      for (unsigned i = 0; i < a.n; ++i) {
        for (unsigned j = 0; j < count; ++j)
          next[i][j] = shift[i][j] = delta[i][j];
        for (unsigned k = 0; k < a.n; ++k) {
          const auto c = a.at(i, k);
          if (!c) continue;
          if (selected) for (unsigned j = 0; j < count; ++j)
            next[i][j] += c * x[k][j];
          if (later) for (unsigned j = 0; j < count; ++j)
            shift[i][j] += c * delta[k][j];
        }
      }
      for (unsigned i = 0; i < a.n; ++i) {
        for (unsigned m = selected; m; m &= m - 1) {
          const auto j = unsigned(__builtin_ctz(m));
          x[i][j] = next[i][j];
        }
        if (later) std::copy_n(shift[i].begin(), count, delta[i].begin());
      }
      if (later) {
        a = a.after(a);
        ++squares;
      }
      active = later;
    }
    return true;
  }
};
} // namespace mundo_x::laplace
