#pragma once

#include "ram_bus.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <ostream>
#include <thread>
#include <vector>

// How many bytes per second each payload mover carries on this host. The
// width of the virtual bus is a build choice; this measures what that choice
// is worth here. It times host copies only: no guest state, no RAM authority.
namespace reverse_windows::bus_caudal {

#if defined(__GNUC__) || defined(__clang__)
#define REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE __attribute__((noinline))
#else
#define REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE
#endif

using Mover = void (*)(std::uint8_t*, const std::uint8_t*, std::size_t);
using BasisMover = void (*)(std::uint8_t*, const std::uint8_t*, const std::uint8_t*, std::size_t);

REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void move_host(std::uint8_t* to, const std::uint8_t* from,
                                                          std::size_t count) {
  std::memmove(to, from, count);
}
REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void move_bus256(std::uint8_t* to, const std::uint8_t* from,
                                                            std::size_t count) {
  cosmic_pc::ram_bus::transfer_width<32>(to, from, count);
}
// Every byte through 64-byte operands, whatever this build selected for
// transfers longer than the inline burst.
REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void move_bus512(std::uint8_t* to, const std::uint8_t* from,
                                                            std::size_t count) {
  if (!count) return;
  if (count == 32) cosmic_pc::ram_bus::detail::transfer32<64>(to, from);
  else if (count <= cosmic_pc::ram_bus::kInlineBurstBytes)
    cosmic_pc::ram_bus::detail::transfer512_short(to, from, count);
  else cosmic_pc::ram_bus::detail::transfer512_bulk(to, from, count);
}
REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void move_selected(std::uint8_t* to, const std::uint8_t* from,
                                                              std::size_t count) {
  cosmic_pc::ram_bus::transfer(to, from, count);
}
REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void basis256(std::uint8_t* to, const std::uint8_t* from,
                                                         const std::uint8_t* basis, std::size_t count) {
  cosmic_pc::ram_bus::transfer_with_basis_width<32>(to, from, basis, count);
}
REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE inline void basis512(std::uint8_t* to, const std::uint8_t* from,
                                                         const std::uint8_t* basis, std::size_t count) {
  cosmic_pc::ram_bus::transfer_with_basis_width<64>(to, from, basis, count);
}

struct Plan {
  // Ascending. The sizes above the inline burst are the rungs on which the
  // 512-bit bulk mover is compared with the host's copy.
  std::vector<std::size_t> sizes{8, 64, 160, 256, 1024, 4096, 65536, std::size_t{1} << 20};
  std::vector<unsigned> lanes{1, 4};
  std::size_t bytes_per_sample = std::size_t{4} << 20;
  std::size_t lane_bytes = std::size_t{1} << 20;
  unsigned rounds = 4;
};

struct Row {
  std::size_t bytes = 0;
  // MiB per second, best round. Zero means not measured.
  std::uint64_t host = 0, bus256 = 0, bus512 = 0, selected = 0, basis256 = 0, basis512 = 0;
};
struct Lanes {
  unsigned lanes = 0;
  std::uint64_t host = 0, bus512 = 0;
};
struct Result {
  std::vector<Row> rows;
  std::vector<Lanes> lanes;
  std::size_t lane_bytes = 0;
  // The longest transfer the 512-bit bulk mover should carry on this host.
  std::size_t bulk512_limit = cosmic_pc::ram_bus::kInlineBurstBytes;
  std::uint64_t elapsed_us = 0;
  bool exact = true;

  // Every key is unique to this object: device reports are also read by
  // tools that look a name up without walking the nesting.
  void write_json(std::ostream& out) const {
    out << "{\"caudal_scope\":\"host-payload-movers\",\"caudal_unit\":\"MiB/s\",\"caudal_selected_bits\":"
        << cosmic_pc::ram_bus::kBeatBytes * 8 << ",\"caudal_selected_bulk512\":"
        << (cosmic_pc::ram_bus::kBeatBytes == 64 && cosmic_pc::ram_bus::kBulk512 ? "true" : "false")
        << ",\"caudal_exact\":" << (exact ? "true" : "false") << ",\"caudal_elapsed_us\":" << elapsed_us
        << ",\"caudal_bulk512_limit_bytes\":" << bulk512_limit
        << ",\"caudal_transfers\":[";
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows[i];
      out << (i ? "," : "") << "{\"caudal_transfer_bytes\":" << row.bytes << ",\"host_mib_s\":" << row.host
          << ",\"bus256_mib_s\":" << row.bus256 << ",\"bus512_mib_s\":" << row.bus512
          << ",\"basis256_mib_s\":" << row.basis256 << ",\"basis512_mib_s\":" << row.basis512 << '}';
    }
    out << "],\"caudal_lane_bytes\":" << lane_bytes << ",\"caudal_parallel\":[";
    for (std::size_t i = 0; i < lanes.size(); ++i)
      out << (i ? "," : "") << "{\"lane_count\":" << lanes[i].lanes << ",\"lanes_host_mib_s\":" << lanes[i].host
          << ",\"lanes_bus512_mib_s\":" << lanes[i].bus512 << '}';
    out << "]}";
  }
};

namespace detail {
using Clock = std::chrono::steady_clock;
inline std::uint64_t mib_per_second(std::uint64_t bytes, std::uint64_t ns) {
  return ns ? static_cast<std::uint64_t>(static_cast<long double>(bytes) * 1e9L / ns / (1 << 20)) : 0;
}

// Small transfers walk a 64 KiB window, so the cost is the mover and not a
// cache miss; a transfer larger than the window is one copy per iteration.
struct Arena {
  static constexpr std::size_t window = 64 << 10;
  std::size_t span;
  std::unique_ptr<std::uint8_t[]> source, target, basis;
  explicit Arena(std::size_t largest) : span(std::max(largest, window) + window + 64),
      source(new std::uint8_t[span]), target(new std::uint8_t[span]), basis(new std::uint8_t[span]) {
    for (std::size_t i = 0; i < span; ++i) {
      source[i] = static_cast<std::uint8_t>(i * 73 + 11);
      basis[i] = static_cast<std::uint8_t>(i * 29 + 5);
      target[i] = 0;
    }
  }
  std::size_t offset(std::size_t iteration, std::size_t bytes) const noexcept {
    return bytes >= window ? 0 : (iteration * 192) % (window - bytes + 1);
  }
};

template <class Copy>
inline std::uint64_t time_ns(const Arena& arena, std::size_t bytes, std::size_t iterations, Copy&& copy) {
  const auto start = Clock::now();
  for (std::size_t i = 0; i < iterations; ++i) {
    const auto at = arena.offset(i, bytes);
    copy(arena.target.get() + at + 3, arena.source.get() + at + 1, arena.basis.get() + at + 5, bytes);
  }
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}
}  // namespace detail

// Walk the rungs upwards while the bulk mover carries at least 3% more than
// the host's copy. Past the last rung it won, half way to the first it lost:
// the sizes between two rungs were not measured. The largest rung must also
// hold with every lane busy, where the two movers part the most.
inline std::size_t choose_bulk512_limit(const Result& result) {
  constexpr auto inline_burst = cosmic_pc::ram_bus::kInlineBurstBytes;
  std::size_t limit = inline_burst;
  for (const auto& row : result.rows) {
    if (row.bytes <= inline_burst) continue;
    if (!row.host || row.bus512 * 100 < row.host * 103) {
      if (limit > inline_burst) limit += (row.bytes - limit) / 2;
      return limit;
    }
    limit = row.bytes;
  }
  if (limit >= result.lane_bytes && !result.lanes.empty()) {
    const auto& busiest = result.lanes.back();
    if (busiest.bus512 * 100 < busiest.host * 103) {
      std::size_t below = inline_burst;
      for (const auto& row : result.rows)
        if (row.bytes > inline_burst && row.bytes < limit) below = row.bytes;
      limit = below;
    }
  }
  return limit;
}

inline Result measure(const Plan& plan = {}) {
  using namespace detail;
  Result result;
  const auto began = Clock::now();
  std::size_t largest = plan.lane_bytes;
  for (const auto bytes : plan.sizes) largest = std::max(largest, bytes);
  Arena arena(largest);

  const std::array<Mover, 4> movers{{move_host, move_bus256, move_bus512, move_selected}};
  const std::array<BasisMover, 2> basis_movers{{basis256, basis512}};
  for (const auto bytes : plan.sizes) {
    if (!bytes) continue;
    Row row;
    row.bytes = bytes;
    const auto iterations = std::max<std::size_t>(1, plan.bytes_per_sample / bytes);
    std::array<std::uint64_t, 6> best;
    best.fill(UINT64_MAX);
    for (unsigned round = 0; round < plan.rounds; ++round) {
      // Rotate the order so no mover always runs on the warmest cache.
      for (unsigned slot = 0; slot < 6; ++slot) {
        const auto which = (slot + round) % 6;
        std::uint64_t ns;
        if (which < 4) {
          const auto mover = movers[which];
          ns = time_ns(arena, bytes, iterations, [mover](auto* to, const auto* from, const auto*, auto count) {
            mover(to, from, count);
          });
          const auto at = arena.offset(iterations - 1, bytes);
          result.exact = result.exact &&
              std::equal(arena.source.get() + at + 1, arena.source.get() + at + 1 + bytes, arena.target.get() + at + 3);
        } else {
          const auto mover = basis_movers[which - 4];
          ns = time_ns(arena, bytes, iterations, [mover](auto* to, const auto* from, const auto* basis, auto count) {
            mover(to, from, basis, count);
          });
          const auto at = arena.offset(iterations - 1, bytes);
          for (std::size_t i = 0; i < bytes; i += std::max<std::size_t>(1, bytes / 97))
            result.exact = result.exact && arena.target[at + 3 + i] ==
                static_cast<std::uint8_t>(arena.source[at + 1 + i] ^ arena.basis[at + 5 + i]);
        }
        best[which] = std::min(best[which], ns);
      }
    }
    const auto moved = static_cast<std::uint64_t>(iterations) * bytes;
    row.host = mib_per_second(moved, best[0]);
    row.bus256 = mib_per_second(moved, best[1]);
    row.bus512 = mib_per_second(moved, best[2]);
    row.selected = mib_per_second(moved, best[3]);
    row.basis256 = mib_per_second(moved, best[4]);
    row.basis512 = mib_per_second(moved, best[5]);
    result.rows.push_back(row);
  }

  // Several lanes at once, each with buffers of its own: what the host's
  // memory carries in total when more than one core is moving payload.
  result.lane_bytes = plan.lane_bytes;
  const auto lane_iterations = std::max<std::size_t>(1, plan.bytes_per_sample / std::max<std::size_t>(1, plan.lane_bytes));
  for (const auto count : plan.lanes) {
    if (!count || !plan.lane_bytes) continue;
    Lanes lanes;
    lanes.lanes = count;
    std::vector<std::unique_ptr<Arena>> arenas;
    for (unsigned lane = 0; lane < count; ++lane) arenas.push_back(std::make_unique<Arena>(plan.lane_bytes));
    for (unsigned which = 0; which < 2; ++which) {
      const auto mover = which ? move_bus512 : move_host;
      std::uint64_t best = UINT64_MAX;
      for (unsigned round = 0; round < plan.rounds; ++round) {
        std::atomic<unsigned> ready{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        for (unsigned lane = 0; lane < count; ++lane) {
          threads.emplace_back([&, lane] {
            ++ready;
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            auto& own = *arenas[lane];
            for (std::size_t i = 0; i < lane_iterations; ++i)
              mover(own.target.get() + 3, own.source.get() + 1, plan.lane_bytes);
          });
        }
        while (ready.load() != count) std::this_thread::yield();
        const auto start = Clock::now();
        go.store(true, std::memory_order_release);
        for (auto& thread : threads) thread.join();
        best = std::min<std::uint64_t>(best, static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count()));
      }
      const auto moved = static_cast<std::uint64_t>(count) * lane_iterations * plan.lane_bytes;
      (which ? lanes.bus512 : lanes.host) = mib_per_second(moved, best);
    }
    result.lanes.push_back(lanes);
  }
  result.bulk512_limit = choose_bulk512_limit(result);
  result.elapsed_us = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - began).count());
  return result;
}

namespace detail {
inline std::atomic<const Result*>& published() noexcept {
  static std::atomic<const Result*> value{nullptr};
  return value;
}
}  // namespace detail

// One short measurement per process, for the device diagnostic. It also
// puts the RAM bus's bulk mover where this host measured it faster.
inline const Result& once() {
  static const Result result = [] {
    auto measured = measure();
    cosmic_pc::ram_bus::bulk512_limit.store(measured.bulk512_limit, std::memory_order_relaxed);
    return measured;
  }();
  detail::published().store(&result, std::memory_order_release);
  return result;
}
// The measurement, if this process has taken it. Never measures.
inline const Result* measured() noexcept {
  return detail::published().load(std::memory_order_acquire);
}

#undef REVERSE_WINDOWS_BUS_CAUDAL_NOINLINE

}  // namespace reverse_windows::bus_caudal
