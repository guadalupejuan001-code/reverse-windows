#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <vector>

namespace reverse_windows {

// Where a long session was at regular moments of host time, so that one
// report taken at the end still tells when each thing happened. The owner
// thread takes a point between runs; nothing here is read by a processor.
class SessionTimeline {
 public:
  enum Column : unsigned {
    HostSeconds, Steps, TranslatedSteps, GuestMilliseconds, WithheldMilliseconds, IdleMilliseconds,
    NvmeCommands, NvmeReadSectors, NvmeWrittenSectors, UsbBytes, UserExceptions, JitCacheTrims, Restarts,
    ServiceFailures, Columns
  };
  using Point = std::array<std::uint64_t, Columns>;
  static constexpr std::uint64_t kFirstIntervalNs = 300'000'000'000ULL;
  static constexpr std::size_t kCapacity = 512;

  bool due(std::uint64_t now_ns) const noexcept {
    return !started_ || now_ns < last_ns_ || now_ns - last_ns_ >= interval_ns_;
  }
  // `point[HostSeconds]` is filled here, from the first point of the session.
  void add(std::uint64_t now_ns, Point point) {
    if (!started_) { started_ = true; origin_ns_ = now_ns; }
    last_ns_ = now_ns;
    point[HostSeconds] = now_ns >= origin_ns_ ? (now_ns - origin_ns_) / 1'000'000'000ULL : 0;
    if (points_.size() == kCapacity) {
      // Keep the whole session at half the detail rather than lose its start.
      std::size_t kept = 0;
      for (std::size_t i = 0; i < points_.size(); i += 2) points_[kept++] = points_[i];
      points_.resize(kept);
      interval_ns_ *= 2;
    }
    points_.push_back(point);
  }
  std::size_t size() const noexcept { return points_.size(); }
  std::uint64_t interval_ns() const noexcept { return interval_ns_; }
  const std::vector<Point>& points() const noexcept { return points_; }

  void write_json(std::ostream& out) const {
    out << "{\"interval_seconds\":" << interval_ns_ / 1'000'000'000ULL
        << ",\"columns\":[\"host_seconds\",\"steps\",\"translated_steps\",\"guest_ms\",\"withheld_ms\",\"idle_ms\","
           "\"nvme_commands\",\"nvme_read_sectors\",\"nvme_written_sectors\",\"usb_bytes\",\"user_exceptions\","
           "\"jit_cache_trims\",\"restarts\",\"user_service_failures\"],\"points\":[";
    for (std::size_t i = 0; i < points_.size(); ++i) {
      out << (i ? ",[" : "[");
      for (unsigned column = 0; column < Columns; ++column) out << (column ? "," : "") << points_[i][column];
      out << ']';
    }
    out << "]}";
  }

 private:
  std::vector<Point> points_;
  std::uint64_t origin_ns_ = 0, last_ns_ = 0, interval_ns_ = kFirstIntervalNs;
  bool started_ = false;
};

} // namespace reverse_windows
