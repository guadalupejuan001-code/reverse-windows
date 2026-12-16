#pragma once

#include "block_disk.hpp"
#include <cstring>
#include <exception>
#include <functional>
#include <optional>
#include <utility>

namespace reverse_windows {

// Only installed on the VM owner. An empty result keeps the ordinary DMA reader.
using DmaDigestProvider = std::function<DmaDigests*(std::size_t)>;
using ReadRepeatingPage = std::function<std::shared_ptr<const RepeatingPage>(std::uint64_t,std::size_t)>;
using ReadSeedPage = std::function<std::optional<mundo_x::EtherSeedPageV1>(std::uint64_t)>;
struct SeedDmaStats {
  std::uint64_t considered_pages = 0, acquired_pages = 0, unavailable_pages = 0, provider_failures = 0;
  std::uint64_t zero_prefix_skips = 0;
};

// Called after a DMA span has been captured. The VM owner serializes the read
// and this acquisition. Each value owns its metadata; later stores cannot
// invalidate pointers because none escape. QSSD still verifies all bytes.
inline void collect_seed_hints(const ReadSeedPage& read, SeedDmaStats& stats,
    std::uint64_t ram, const std::uint8_t* captured, std::size_t bytes, std::uint64_t disk,
    std::size_t operand_offset, BlockDisk::SeedHints& hints) {
  constexpr auto page = mundo_x::EtherSeedPageV1::page_bytes;
  if (!read || !bytes) return;
  const auto skip = (page - ram % page) % page;
  if (skip > bytes || (disk + skip) % page) return;
  for (auto at = std::size_t(skip); bytes - at >= page; at += page) {
    ++stats.considered_pages;
    // A cheap eligibility heuristic on bytes already captured by DMA, never a
    // zero-page assertion. A generated page can have this prefix too: skipping
    // its hint leaves the full normal encoder responsible for every byte.
    std::uint64_t first, second;
    std::memcpy(&first, captured + at, sizeof(first));
    std::memcpy(&second, captured + at + sizeof(first), sizeof(second));
    if (!(first | second)) { ++stats.zero_prefix_skips; continue; }
    try {
      auto snapshot = read(ram + at);
      if (!snapshot) { ++stats.unavailable_pages; continue; }
      hints.push_back({operand_offset + at, std::move(*snapshot)});
      ++stats.acquired_pages;
    } catch (const std::exception&) {
      // An optional optimization cannot fail a completed ordinary DMA read.
      // Count the fallback; never acknowledge a recipe we could not acquire.
      ++stats.provider_failures;
    }
  }
}

} // namespace reverse_windows
