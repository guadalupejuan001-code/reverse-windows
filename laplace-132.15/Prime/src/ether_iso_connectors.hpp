#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unistd.h>

namespace reverse_windows {

inline bool read_optical_at(int fd, std::uint64_t offset, std::uint8_t* target,
                            std::size_t count, std::atomic<std::uint64_t>* pread_calls = nullptr) noexcept {
  while (count) {
    const auto bytes = std::min(count, static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
    if (pread_calls) pread_calls->fetch_add(1, std::memory_order_relaxed);
    const auto got = ::pread(fd, target, bytes, static_cast<off_t>(offset));
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    const auto read = static_cast<std::size_t>(got);
    target += read;
    offset += read;
    count -= read;
  }
  return true;
}

// An immutable optical extent is a source rule. Resolving one needs only
// its coordinates and the original descriptor. Independent requests can
// resolve simultaneously without a shared seek position or payload cache.
class EtherIsoConnectors {
 public:
  static constexpr std::uint64_t kExtentBytes = 1ULL << 20;

  struct Extent {
    std::uint64_t source_offset;
    std::size_t bytes;
  };

  // The session owns the descriptor and outlives these rules.
  EtherIsoConnectors(int fd, std::uint64_t bytes) noexcept : fd_(fd), bytes_(bytes) {}

  std::uint64_t extent_count() const noexcept {
    return bytes_ / kExtentBytes + (bytes_ % kExtentBytes != 0);
  }

  Extent extent(std::uint64_t index) const noexcept {
    if (index >= extent_count()) return {bytes_, 0};
    const auto first = index * kExtentBytes;
    return {first, static_cast<std::size_t>(std::min(kExtentBytes, bytes_ - first))};
  }

  bool read(std::uint64_t offset, std::uint8_t* target, std::size_t count,
            std::atomic<std::uint64_t>* pread_calls = nullptr) const noexcept {
    if (bytes_ > std::uint64_t(std::numeric_limits<off_t>::max()) ||
        offset > bytes_ || count > bytes_ - offset || (count && !target)) return false;
    while (count) {
      const auto rule = extent(offset / kExtentBytes);
      const auto inside = static_cast<std::size_t>(offset - rule.source_offset);
      const auto part = std::min(count, rule.bytes - inside);
      if (!read_optical_at(fd_, rule.source_offset + inside, target, part, pread_calls)) return false;
      offset += part;
      target += part;
      count -= part;
    }
    return true;
  }

 private:
  int fd_;
  std::uint64_t bytes_;
};

}  // namespace reverse_windows
