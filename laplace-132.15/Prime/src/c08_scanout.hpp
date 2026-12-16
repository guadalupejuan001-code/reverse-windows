#pragma once

#include "c08_gpu_protocol.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

namespace reverse_windows {

// A display owned by C08 has its own pixels. BasicDisplay may continue to
// write the firmware framebuffer; those stores must never overwrite C08.
// The VM owner thread serializes MMIO, acquisition and capture, as for VBE.
class C08Scanout {
 public:
  struct Bounds { std::uint16_t begin = RWGPU_PAGE_BYTES, end = 0; };

  static bool valid_mode(unsigned width, unsigned height, unsigned pitch) noexcept {
    return width && height && width <= RWGPU_MAX_WIDTH && height <= RWGPU_MAX_HEIGHT &&
        pitch >= std::uint64_t(width) * 4 && !(pitch & 3U) &&
        std::uint64_t(pitch) * height <= RWGPU_SCANOUT_BAR_BYTES;
  }

  void acquire(unsigned width, unsigned height, unsigned pitch, std::vector<std::uint8_t> pixels) {
    if (!valid_mode(width, height, pitch) || pixels.size() != std::uint64_t(pitch) * height)
      throw std::invalid_argument("Invalid C08 scanout mode");
    // Allocate every fallible piece before publishing new display ownership.
    std::vector<Bounds> bounds((pixels.size() + RWGPU_PAGE_BYTES - 1) / RWGPU_PAGE_BYTES);
    std::vector<std::uint32_t> pages;
    pages.reserve(bounds.size());
    pixels_ = std::move(pixels);
    bounds_ = std::move(bounds);
    pages_ = std::move(pages);
    width_ = width;
    height_ = height;
    pitch_ = pitch;
    full_ = owned_ = true;
    ++generation_;
  }

  void release() noexcept {
    if (!owned_) return;
    owned_ = false;
    full_ = false;
    width_ = height_ = pitch_ = 0;
    std::vector<std::uint8_t>().swap(pixels_);
    std::vector<Bounds>().swap(bounds_);
    std::vector<std::uint32_t>().swap(pages_);
    ++generation_;
  }

  bool owned() const noexcept { return owned_; }
  unsigned width() const noexcept { return width_; }
  unsigned height() const noexcept { return height_; }
  unsigned pitch() const noexcept { return pitch_; }
  std::size_t bytes() const noexcept { return pixels_.size(); }
  std::uint64_t generation() const noexcept { return generation_; }
  bool pending() const noexcept { return owned_ && (full_ || !pages_.empty()); }
  bool full() const noexcept { return full_; }
  const std::vector<std::uint32_t>& pages() const noexcept { return pages_; }
  Bounds bounds(std::uint32_t page) const { return bounds_.at(page); }

  void acknowledge() noexcept {
    for (const auto page : pages_) bounds_[page] = {};
    pages_.clear();
    full_ = false;
  }

  std::size_t read(std::uint64_t offset, std::uint8_t* out, std::size_t size) const noexcept {
    if (!owned_ || offset >= pixels_.size()) return 0;
    const auto bytes = std::min<std::size_t>(size, pixels_.size() - std::size_t(offset));
    if (bytes) std::memcpy(out, pixels_.data() + offset, bytes);
    return bytes;
  }

  std::size_t write(std::uint64_t offset, const std::uint8_t* data, std::size_t size) noexcept {
    if (!owned_ || offset >= pixels_.size()) return 0;
    const auto bytes = std::min<std::size_t>(size, pixels_.size() - std::size_t(offset));
    if (!bytes) return 0;
    std::memcpy(pixels_.data() + offset, data, bytes);
    if (!full_) {
      const auto end = std::size_t(offset) + bytes;
      for (auto page = std::size_t(offset) / RWGPU_PAGE_BYTES; page <= (end - 1) / RWGPU_PAGE_BYTES; ++page) {
        auto& bound = bounds_[page];
        if (!bound.end) pages_.push_back(static_cast<std::uint32_t>(page));
        const auto start = page * RWGPU_PAGE_BYTES;
        bound.begin = static_cast<std::uint16_t>(std::min<std::size_t>(bound.begin, std::max<std::size_t>(offset, start) - start));
        bound.end = static_cast<std::uint16_t>(std::max<std::size_t>(bound.end, std::min<std::size_t>(end - start, RWGPU_PAGE_BYTES)));
      }
    }
    return bytes;
  }

 private:
  unsigned width_ = 0, height_ = 0, pitch_ = 0;
  bool owned_ = false, full_ = false;
  std::uint64_t generation_ = 0;
  std::vector<std::uint8_t> pixels_;
  std::vector<Bounds> bounds_;
  std::vector<std::uint32_t> pages_;
};

} // namespace reverse_windows
