#pragma once

#include "x86_ether_arm64.hpp"
#include <chrono>
#include <cstdint>

namespace reverse_windows {

// A session timebase sampled by the host. No work is scheduled between samples.
class EtherExecutionClock {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto kFrequencyHz = cosmic_pc::ether_arm64::kExecutionTargetHz;
  static constexpr std::uint64_t kNanosecondsPerSecond = 1'000'000'000;
  static_assert(kFrequencyHz % kNanosecondsPerSecond == 0);
  static constexpr auto kCyclesPerNanosecond = kFrequencyHz / kNanosecondsPerSecond;

  struct Phase {
    std::uint64_t seconds = 0;
    std::uint64_t cycle_in_second = 0;
  };

  struct Window {
    Phase begin;
    Phase end;

    // A planned engine window is at most 8 ms. Its endpoints may straddle a second.
    std::uint64_t cycles() const noexcept {
      return (end.seconds - begin.seconds) * kFrequencyHz +
          end.cycle_in_second - begin.cycle_in_second;
    }
  };

  explicit EtherExecutionClock(Clock::time_point origin = Clock::now()) noexcept
      : origin_(origin) {}

  Phase phase(Clock::time_point observed) const noexcept {
    if (observed <= origin_) return {};
    const auto ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(observed - origin_).count());
    // Store the phase in two parts so weeks of continuous operation cannot wrap a cycle counter.
    return {ns / kNanosecondsPerSecond, ns % kNanosecondsPerSecond * kCyclesPerNanosecond};
  }

  Window window(Clock::time_point begin, Clock::time_point end) const noexcept {
    return {phase(begin), phase(end)};
  }

 private:
  Clock::time_point origin_;
};

} // namespace reverse_windows
