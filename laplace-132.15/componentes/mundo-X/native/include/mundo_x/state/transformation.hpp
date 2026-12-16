#pragma once

// The contract every transformation of the machine goes through, and the
// authority that publishes it.
//
// A component does not change the state on its own. It describes what it
// wants to become true: the versions it looked at, what it reads and writes,
// until when that holds, and what it would cost. Mundo X decides: it checks
// that the versions are still the ones captured, publishes the result and its
// observable effects in order, and tells Bridge X which regions changed. If a
// version moved, nothing is published and the canonical route runs instead.

#include "mundo_x/state/bridge_x.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace mundo_x::state {

struct Span {
  Component component = Component::Memory;
  std::uint64_t authority = 0, first = 0, length = 0;
};

struct VersionUse {
  std::uint64_t authority = 0, serial = 0;
  // Returns the serial the state has now. Captured serial != current -> stale.
  std::function<std::uint64_t()> current;
};

// Which law of Mundo X resolves it. One counter set per class, so the map of
// what lives under the architecture is read from the machine, not from prose.
enum class Law : std::uint8_t {
  StorageToMemory,  // a device read becomes relations in RAM
  RegionAssign,     // a processor initialises a region (zeroing, fills)
  RegionRelate,     // a processor copies a region: the destination cites the origin
  Evolution,        // Laplace: n steps of a known law resolved as one
  Count
};

struct Transformation {
  Law law = Law::RegionAssign;
  std::vector<VersionUse> inputs;
  std::vector<Span> reads, writes;
  std::uint64_t instant = 0;        // virtual time at which it is published
  std::uint64_t horizon = 0;        // last virtual instant it may cover (0 = this instant only)
  std::uint64_t cost = 0;           // estimated host work of resolving by rule, in bytes touched
  std::uint64_t canonical_cost = 0; // host work of the conventional route, in bytes touched
  std::uint64_t equivalent_steps = 0;  // guest instructions the result stands for
  // Cheap check, right before publication, of everything not covered by a
  // version: permissions, ranges, a device still enabled.
  std::function<bool()> valid;
  // Apply the result and its observable effects in architectural order.
  // false: nothing was changed. It must not fail half-way.
  std::function<bool()> publish;
};

enum class Outcome : std::uint8_t { Published, Stale, Invalid, Costlier, Failed, Count };

class Authority {
 public:
  struct LawStats {
    std::uint64_t outcomes[static_cast<std::size_t>(Outcome::Count)] = {};
    std::uint64_t cost = 0, canonical_cost = 0, equivalent_steps = 0, spans_written = 0;
  };

  BridgeX& bridge() noexcept { return bridge_; }
  const BridgeX& bridge() const noexcept { return bridge_; }

  // A new identity for a state that components will cite (a RAM, a journal).
  std::uint64_t new_authority() noexcept { return next_authority_.fetch_add(1, std::memory_order_relaxed); }

  Outcome resolve(const Transformation& t) {
    auto& stats = laws_[static_cast<std::size_t>(t.law)];
    const auto finish = [&](Outcome outcome) {
      stats.outcomes[static_cast<std::size_t>(outcome)].fetch_add(1, std::memory_order_relaxed);
      return outcome;
    };
    if (t.canonical_cost && t.cost >= t.canonical_cost) return finish(Outcome::Costlier);
    for (const auto& use : t.inputs)
      if (use.current && use.current() != use.serial) return finish(Outcome::Stale);
    if (t.valid && !t.valid()) return finish(Outcome::Invalid);
    if (!t.publish || !t.publish()) return finish(Outcome::Failed);
    stats.cost.fetch_add(t.cost, std::memory_order_relaxed);
    stats.canonical_cost.fetch_add(t.canonical_cost, std::memory_order_relaxed);
    stats.equivalent_steps.fetch_add(t.equivalent_steps, std::memory_order_relaxed);
    stats.spans_written.fetch_add(t.writes.size(), std::memory_order_relaxed);
    for (const auto& span : t.writes)
      bridge_.emit({span.component, Effect::Assigned, span.authority, 0, span.first, span.length, t.instant});
    return finish(Outcome::Published);
  }

  LawStats stats(Law law) const noexcept {
    const auto& from = laws_[static_cast<std::size_t>(law)];
    LawStats out;
    for (std::size_t i = 0; i < static_cast<std::size_t>(Outcome::Count); ++i)
      out.outcomes[i] = from.outcomes[i].load(std::memory_order_relaxed);
    out.cost = from.cost.load(std::memory_order_relaxed);
    out.canonical_cost = from.canonical_cost.load(std::memory_order_relaxed);
    out.equivalent_steps = from.equivalent_steps.load(std::memory_order_relaxed);
    out.spans_written = from.spans_written.load(std::memory_order_relaxed);
    return out;
  }

 private:
  struct Counters {
    std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Outcome::Count)> outcomes{};
    std::atomic<std::uint64_t> cost{0}, canonical_cost{0}, equivalent_steps{0}, spans_written{0};
  };
  BridgeX bridge_;
  std::atomic<std::uint64_t> next_authority_{1};
  std::array<Counters, static_cast<std::size_t>(Law::Count)> laws_{};
};

}  // namespace mundo_x::state
