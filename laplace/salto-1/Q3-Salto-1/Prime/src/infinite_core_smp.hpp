#pragma once

#include "mundo_x/infinite_core.hpp"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace reverse_windows {

// One InfiniteCore execution link per vCPU, including the BSP. Each AP startup-vector bit is
// carried by a Bell pair: the individual endpoints stay in superposition,
// and their joint Z parity is the deterministic bit seen by the x86 AP.
// The coordinator and the shared-bus lock serialize all accesses.
class InfiniteCoreSmp {
 public:
  struct Stats {
    std::uint32_t connected_mask = 0, pending_mask = 0, ready_mask = 0;
    std::uint32_t superposition_verified_mask = 0, dispatched_mask = 0;
    std::uint64_t init_links = 0, sipi_links_loaded = 0, sipi_transfers = 0;
    std::uint64_t core_revision = 0, bsp_boot_links = 0;
  };

  explicit InfiniteCoreSmp(std::uint32_t connected) {
    stats_.connected_mask = connected;
  }

  bool connected(unsigned id) const noexcept { return stats_.connected_mask & mask(id); }
  std::uint32_t verified_lanes() const noexcept {
    return stats_.ready_mask & stats_.connected_mask & stats_.superposition_verified_mask &
           ~stats_.pending_mask;
  }
  bool permits_execution(unsigned id) const noexcept {
    return (stats_.connected_mask & stats_.ready_mask & mask(id)) != 0;
  }

  // The BSP starts at the normal reset entry, not via SIPI.
  void activate_bsp() {
    require_connected(0);
    if (stats_.ready_mask & mask(0)) throw std::logic_error("InfiniteCore BSP already active");
    activate_link(0);
    ++stats_.bsp_boot_links;
  }

  // Host lanes are resources, not separate classes of guest CPUs.
  unsigned dispatch_job(unsigned position, unsigned count, unsigned rotation,
                        unsigned fixed_jobs) const noexcept {
    if (position < fixed_jobs) return position;
    return fixed_jobs + (position - fixed_jobs + rotation) % (count - fixed_jobs);
  }

  void receive_init(unsigned id) {
    require_connected(id);
    const auto keep = ~mask(id);
    if (stats_.ready_mask & mask(id)) {
      auto activation = endpoints(id, 8);
      core_.apply({{'X', std::move(activation.second), {}}});
    }
    stats_.pending_mask &= keep;
    stats_.ready_mask &= keep;
    stats_.superposition_verified_mask &= keep;
    ++stats_.init_links;
  }

  void receive_sipi(unsigned id, std::uint8_t vector) {
    require_connected(id);
    if ((stats_.pending_mask | stats_.ready_mask) & mask(id))
      throw std::logic_error("InfiniteCore duplicate or online AP SIPI");
    std::vector<mundo_x::InfiniteCore::Gate> flips;
    for (unsigned bit = 0; bit < 8; ++bit) {
      auto pair = endpoints(id, bit);
      if (parity(pair) != bool(vector & (1U << bit)))
        flips.push_back({'X', std::move(pair.second), {}});
    }
    if (!flips.empty()) core_.apply(flips);
    stats_.pending_mask |= mask(id);
    ++stats_.sipi_links_loaded;
  }

  std::uint8_t take_sipi(unsigned id) {
    require_connected(id);
    if (!(stats_.pending_mask & mask(id)))
      throw std::logic_error("InfiniteCore AP startup without a pending SIPI");
    std::uint8_t vector = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
      const auto pair = endpoints(id, bit);
      verify_superposition(core_, pair);
      if (parity(pair)) vector |= std::uint8_t(1U << bit);
    }
    activate_link(id);
    stats_.pending_mask &= ~mask(id);
    ++stats_.sipi_transfers;
    return vector;
  }

  Stats stats() const {
    auto result = stats_;
    result.core_revision = core_.stats().revision;
    return result;
  }

 private:
  using Endpoints = std::pair<std::string, std::string>;
  static std::uint32_t mask(unsigned id) noexcept { return id < 32 ? std::uint32_t{1} << id : 0; }
  void require_connected(unsigned id) const {
    if (!connected(id)) throw std::logic_error("InfiniteCore AP has no configured link");
  }
  void activate_link(unsigned id) {
    const auto activation = endpoints(id, 8);
    auto candidate = core_;
    candidate.apply({{'X', activation.second, {}}});
    verify_superposition(candidate, activation);
    if (read_parity(candidate, activation) != -1.0)
      throw std::logic_error("InfiniteCore execution link did not activate");
    core_ = std::move(candidate);
    stats_.ready_mask |= mask(id);
    stats_.superposition_verified_mask |= mask(id);
  }
  static Endpoints endpoints(unsigned id, unsigned bit) {
    const auto first = 2 * (id * 9 + bit);
    return {std::to_string(first), std::to_string(first + 1)};
  }
  static void verify_superposition(const mundo_x::InfiniteCore& core, const Endpoints& pair) {
    if (core.probability_one(pair.first) != 0.5 || core.probability_one(pair.second) != 0.5 ||
        core.expectation({{pair.first, 'X'}, {pair.second, 'X'}}) != 1.0)
      throw std::logic_error("InfiniteCore AP startup lost its Bell connection");
  }
  static double read_parity(const mundo_x::InfiniteCore& core, const Endpoints& pair) {
    return core.expectation({{pair.first, 'Z'}, {pair.second, 'Z'}});
  }
  bool parity(const Endpoints& pair) const {
    const auto zz = read_parity(core_, pair);
    if (zz != 1.0 && zz != -1.0)
      throw std::logic_error("InfiniteCore AP startup bit has indeterminate parity");
    return zz < 0;
  }

  mundo_x::InfiniteCore core_{mundo_x::InfiniteCore::Background::BellPairs};
  Stats stats_{};
};

} // namespace reverse_windows
