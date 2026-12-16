#pragma once

#include <cstddef>
#include <cstdint>

namespace reverse_windows {

struct PrimePciEcam {
  // One bus address bit is the minimum ECAM decoder. Only bus zero has
  // populated slots. The aperture lies in the legacy high MMIO hole.
  static constexpr std::uint64_t base = 0xff000000ULL;
  static constexpr unsigned segment = 0, start_bus = 0, end_bus = 1;
  static constexpr std::uint64_t bytes = (end_bus - start_bus + 1ULL) << 20;
  static_assert(base % bytes == 0);

  static constexpr bool owns(std::uint64_t address) noexcept {
    return address >= base && address - base < bytes;
  }
  static constexpr bool claims(std::uint64_t address, std::size_t length) noexcept {
    return length && address < base + bytes && (address >= base || length > base - address);
  }
};

} // namespace reverse_windows
