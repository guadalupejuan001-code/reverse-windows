#pragma once

// One address space for everything immutable the machine can cite.
//
// Each mounted Source owns a slot of 2^48 offsets. A single 64-bit number then
// names "this byte of that version of that component", which is what lets a
// memory page be a reference to a disk record without either side copying or
// translating: both hold the same identity. The first mount sits at offset 0,
// so a machine with one medium keeps that medium's own offsets.

#include "mundo_x/state/rule.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>

namespace mundo_x::state {

class ImmutableSpace final : public Source {
 public:
  static constexpr std::uint64_t kSlot = std::uint64_t{1} << 48;
  static constexpr std::size_t kMaxMounts = 8;

  explicit ImmutableSpace(std::uint64_t authority) : authority_(authority) {}

  // Returns the base offset of the source in this space. Mounting the same
  // source again returns the same base. A base, once given, never moves.
  std::uint64_t mount(std::shared_ptr<const Source> source) {
    if (!source || source->bytes() > kSlot) throw std::invalid_argument("ImmutableSpace source");
    std::lock_guard<std::mutex> hold(mutex_);
    const auto count = count_.load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < count; ++i)
      if (mounts_[i] == source) return i * kSlot;
    if (count == kMaxMounts) throw std::length_error("ImmutableSpace is full");
    mounts_[count] = std::move(source);
    count_.store(count + 1, std::memory_order_release);
    return count * kSlot;
  }

  std::optional<std::uint64_t> base_of(const Source* source) const noexcept {
    const auto count = count_.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i)
      if (mounts_[i].get() == source) return i * kSlot;
    return std::nullopt;
  }
  std::size_t mounted() const noexcept { return count_.load(std::memory_order_acquire); }

  std::uint64_t authority() const noexcept override { return authority_; }
  std::uint64_t bytes() const noexcept override { return kMaxMounts * kSlot; }

  // Bytes past the end of a source, inside its slot, read as zero: a cache
  // line may overhang the last record, and nothing ever cites the overhang.
  bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const override {
    while (count) {
      const auto slot = offset / kSlot;
      if (slot >= count_.load(std::memory_order_acquire)) return false;
      const auto inside = offset % kSlot;
      const auto& source = *mounts_[slot];
      const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(count, kSlot - inside));
      const auto size = source.bytes();
      const auto present = inside < size ? static_cast<std::size_t>(std::min<std::uint64_t>(chunk, size - inside)) : 0;
      if (present && !source.read(inside, output, present)) return false;
      if (present < chunk) std::memset(output + present, 0, chunk - present);
      offset += chunk;
      output += chunk;
      count -= chunk;
    }
    return true;
  }

 private:
  const std::uint64_t authority_;
  std::mutex mutex_;
  std::array<std::shared_ptr<const Source>, kMaxMounts> mounts_;
  std::atomic<std::size_t> count_{0};
};

// A Source made from a reader function, for media that already exist behind
// one (the installation ISO).
class FunctionSource final : public Source {
 public:
  using Read = std::function<bool(std::uint64_t, std::uint8_t*, std::size_t)>;
  FunctionSource(std::uint64_t authority, std::uint64_t bytes, Read read)
      : authority_(authority), bytes_(bytes), read_(std::move(read)) {}
  std::uint64_t authority() const noexcept override { return authority_; }
  std::uint64_t bytes() const noexcept override { return bytes_; }
  bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const override {
    return offset <= bytes_ && count <= bytes_ - offset && read_ && read_(offset, output, count);
  }

 private:
  const std::uint64_t authority_, bytes_;
  const Read read_;
};

}  // namespace mundo_x::state
