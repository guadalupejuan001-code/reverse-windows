#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reverse_windows {

// IA-PC HPET 1.0a. Three comparators are available through the I/O APIC.
// The first also supports periodic mode. Legacy replacement and FSB delivery
// are deliberately absent so that the existing PIT and RTC remain independent.
class HpetC06 {
 public:
  static constexpr std::uint64_t base = 0xfed00000;
  static constexpr std::size_t aperture = 1024;
  static constexpr std::uint64_t frequency = 10'000'000;
  static constexpr std::uint32_t period_fs = 100'000'000;
  static constexpr std::uint8_t minimum_periodic_ticks = 2;
  static constexpr unsigned timer_count = 3;
  static constexpr unsigned first_irq = 16;
  static constexpr std::uint32_t routes = 0x00ff0000U;
  static constexpr std::uint32_t event_timer_block_id =
      (0x1b36U << 16U) | (1U << 13U) | ((timer_count - 1U) << 8U) | 1U;

  static bool owns(std::uint64_t address) noexcept {
    return address >= base && address - base < aperture;
  }
  static bool claims(std::uint64_t start, std::size_t bytes) noexcept {
    return bytes && start < base + aperture && (start >= base || bytes > base - start);
  }

  bool enabled() const noexcept { return enabled_; }
  std::uint64_t ticks(std::uint64_t source_now) const noexcept {
    return enabled_ && source_now > last_sample_ ? counter_ + (source_now - last_sample_) : counter_;
  }
  std::uint64_t reads() const noexcept { return reads_; }
  std::uint64_t writes() const noexcept { return writes_; }

  std::uint64_t read(std::uint64_t address, unsigned width) {
    ++reads_;
    const auto offset = unsigned(address - base);
    return (reg(offset & ~7U) >> ((offset & 7U) * 8U)) & value_mask(width);
  }
  void write(std::uint64_t address, unsigned width, std::uint64_t value) {
    ++writes_;
    const auto offset = unsigned(address - base);
    const auto shift = (offset & 7U) * 8U;
    const auto mask = value_mask(width) << shift;
    const auto bits = (value << shift) & mask;
    const auto index = offset & ~7U;
    const auto replace = [=](std::uint64_t previous) { return (previous & ~mask) | bits; };

    if (index == kConfig) {
      enabled_ = (replace(enabled_) & 1U) != 0;
    } else if (index == kStatus) {
      status_ &= ~std::uint32_t(bits);
    } else if (index == kCounter) {
      if (!enabled_) counter_ = replace(counter_);
    } else if (index >= kTimerBase && index < kTimerBase + kTimerPitch * timer_count) {
      const unsigned number = (index - kTimerBase) / kTimerPitch;
      auto& timer = timers_[number];
      const auto field = (index - kTimerBase) % kTimerPitch;
      if (field == 0) {
        const unsigned supported = kLevel | kInterrupt | kNarrow | kRoute |
                                   (number == 0 ? kPeriodic | kSetValue : 0);
        timer.config = std::uint32_t(replace(timer.config)) & supported;
        if (!(timer.config & kPeriodic)) timer.config &= ~kSetValue;
        if (!(timer.config & kLevel)) status_ &= ~(1U << number);
      } else if (field == 8) {
        const auto width_mask = counter_mask(timer);
        if (timer.config & kPeriodic) timer.interval = replace(timer.interval) & width_mask;
        if (!(timer.config & kPeriodic) || (timer.config & kSetValue))
          timer.match = replace(timer.match) & width_mask;
        if ((mask & width_mask) != 0) timer.config &= ~kSetValue;
      }
    }
  }

  // Sync to the board's monotonic device oscillator. Return new edge-triggered
  // interrupts by GSI. Level-triggered interrupts stay asserted until W1C.
  std::uint32_t sample(std::uint64_t source_now) noexcept {
    if (source_now <= last_sample_) return 0;
    const auto elapsed = source_now - last_sample_;
    last_sample_ = source_now;
    if (!enabled_) return 0;

    std::uint32_t edges = 0;
    for (unsigned number = 0; number < timer_count; ++number) {
      auto& timer = timers_[number];
      const auto distance = distance_to_match(timer);
      const auto narrow_wrap = distance_to_wrap(timer);
      const bool hit = distance && distance <= elapsed;
      if (hit && (timer.config & kPeriodic) && timer.interval) {
        const auto periods = 1 + (elapsed - distance) / timer.interval;
        timer.match = (timer.match + periods * timer.interval) & counter_mask(timer);
      }
      if (!hit && (!narrow_wrap || narrow_wrap > elapsed)) continue;
      if (timer.config & kLevel) status_ |= 1U << number;
      else edges |= irq_bit(timer);
    }
    counter_ += elapsed;
    return edges;
  }

  std::uint32_t level_lines() const noexcept {
    if (!enabled_ || !status_) return 0;
    std::uint32_t lines = 0;
    for (unsigned number = 0; number < timer_count; ++number)
      if ((status_ & (1U << number)) && (timers_[number].config & kLevel))
        lines |= irq_bit(timers_[number]);
    return lines;
  }
  std::uint64_t ticks_to_next_interrupt() const noexcept {
    if (!enabled_) return 0;
    auto delta = std::numeric_limits<std::uint64_t>::max();
    for (unsigned number = 0; number < timer_count; ++number) {
      const auto& timer = timers_[number];
      if (!irq_bit(timer) || ((timer.config & kLevel) && (status_ & (1U << number)))) continue;
      if (const auto distance = distance_to_match(timer)) delta = std::min(delta, distance);
      if (const auto wrap = distance_to_wrap(timer)) delta = std::min(delta, wrap);
    }
    return delta == std::numeric_limits<std::uint64_t>::max() ? 0 : delta;
  }

 private:
  static constexpr unsigned kCapabilities = 0x00, kConfig = 0x10, kStatus = 0x20, kCounter = 0xf0;
  static constexpr unsigned kTimerBase = 0x100, kTimerPitch = 0x20;
  static constexpr unsigned kLevel = 1U << 1U, kInterrupt = 1U << 2U,
                            kPeriodic = 1U << 3U, kPeriodicCap = 1U << 4U,
                            kSizeCap = 1U << 5U, kSetValue = 1U << 6U,
                            kNarrow = 1U << 8U, kRoute = 0x1fU << 9U;
  struct Timer {
    std::uint32_t config = 0;
    std::uint64_t match = UINT64_MAX, interval = 0;
  };
  static std::uint64_t value_mask(unsigned width) noexcept {
    return width == 8 ? UINT64_MAX : (std::uint64_t{1} << (width * 8U)) - 1;
  }
  static std::uint64_t counter_mask(const Timer& timer) noexcept {
    return (timer.config & kNarrow) ? UINT32_MAX : UINT64_MAX;
  }
  static std::uint32_t irq_bit(const Timer& timer) noexcept {
    return (timer.config & kInterrupt) ? (1U << ((timer.config & kRoute) >> 9U)) & routes : 0;
  }
  std::uint64_t distance_to_match(const Timer& timer) const noexcept {
    const auto distance = (timer.match - counter_) & counter_mask(timer);
    return !distance && (timer.config & kNarrow) ? (UINT64_C(1) << 32U) : distance;
  }
  std::uint64_t distance_to_wrap(const Timer& timer) const noexcept {
    return ((timer.config & (kNarrow | kPeriodic)) == kNarrow)
        ? (UINT64_C(1) << 32U) - std::uint32_t(counter_) : 0;
  }
  std::uint64_t reg(unsigned offset) const noexcept {
    if (offset == kCapabilities) return (std::uint64_t(period_fs) << 32U) | event_timer_block_id;
    if (offset == kConfig) return enabled_;
    if (offset == kStatus) return status_;
    if (offset == kCounter) return counter_;
    if (offset >= kTimerBase && offset < kTimerBase + kTimerPitch * timer_count) {
      const unsigned number = (offset - kTimerBase) / kTimerPitch;
      const auto& timer = timers_[number];
      const auto field = (offset - kTimerBase) % kTimerPitch;
      if (field == 0)
        return (std::uint64_t(routes) << 32U) | timer.config | kSizeCap | (number == 0 ? kPeriodicCap : 0);
      if (field == 8) return timer.match & counter_mask(timer);
    }
    return 0;
  }

  std::array<Timer, timer_count> timers_{};
  std::uint64_t last_sample_ = 0, counter_ = 0, reads_ = 0, writes_ = 0;
  std::uint32_t status_ = 0;
  bool enabled_ = false;
};

} // namespace reverse_windows
