#pragma once

#include "c08_gpu_protocol.h"
#include "graphics_page_residency.hpp"
#include "qssd_disk.hpp"
#include "vram_bus512.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#ifndef REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY
#define REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY 0
#endif

#ifndef REVERSE_WINDOWS_GPU_READ_VIEW
#define REVERSE_WINDOWS_GPU_READ_VIEW 1
#endif

#ifndef REVERSE_WINDOWS_GPU_WRITE_VIEW
#define REVERSE_WINDOWS_GPU_WRITE_VIEW 1
#endif

#ifndef REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
#define REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512 0
#endif

namespace reverse_windows {

class GpuVram {
 public:
  static constexpr std::uint64_t kBytes = RWGPU_LOGICAL_BYTES;
  static constexpr std::uint64_t kLegacyBackingBytes =
      ((kBytes + QssdDisk::kGiB - 1) / QssdDisk::kGiB) * QssdDisk::kGiB;
  static constexpr std::size_t kPageBytes = QssdDisk::kBlockSize;
  static constexpr std::size_t kTransferBytes = QssdDisk::kMaxBulkTransactionBytes;
  static constexpr std::size_t kResidentBytes = 8U * 1024U * 1024U;
  static constexpr std::size_t kDrawResidentPages = 128;
  static constexpr std::size_t kDrawResidentBytes = kDrawResidentPages * kPageBytes;
  static_assert(kBytes % kPageBytes == 0 && kResidentBytes % kPageBytes == 0 &&
                kPageBytes == RWGPU_PAGE_BYTES && kTransferBytes == RWGPU_DIRECT_TRANSFER_BYTES);

  enum class Result { Complete, InvalidRange, Unavailable };
  enum class ReadViewStatus { Ready, NotCacheable, InvalidRange, Unavailable };
  enum class WriteViewStatus { Complete, NotCacheable, InvalidRange, Unavailable };

  static bool valid_range(std::uint64_t offset, std::uint64_t size) noexcept {
    return offset <= kBytes && size <= kBytes - offset;
  }

  explicit GpuVram(std::filesystem::path path, std::shared_ptr<SmpWorkers> workers = {})
      : path_(std::move(path)), bulk_workers_(std::move(workers)) {}

  bool power_on() noexcept {
    try { volume(); return true; }
    catch (const std::exception&) { return false; }
  }
  bool backing_ready() const noexcept { return bool(disk_); }

  // A view stays valid until this device's next cache update or reset.
  // The device and guest RAM are accessed by the same VM thread.
  const std::uint8_t* resident_read(std::uint64_t offset, std::size_t size) const noexcept {
    if (!size || !valid_range(offset, size)) return nullptr;
    const auto position = std::size_t(offset % kResidentBytes);
    return resident_range(offset, position, size) ? resident_.get() + position : nullptr;
  }

  // Fill a contiguous cache window directly from its durable backing. The
  // returned view is borrowed until the next cache update/reset, exactly like
  // resident_read(). A synchronous DMA may consume it without another host
  // staging buffer. NotCacheable requests retain the ordinary read() path.
  ReadViewStatus prepare_read_view(std::uint64_t offset, std::size_t size,
                                   const std::uint8_t*& output) {
    output = nullptr;
    if (!valid_range(offset, size)) return ReadViewStatus::InvalidRange;
#if REVERSE_WINDOWS_GPU_READ_VIEW
    const auto position = std::size_t(offset % kResidentBytes);
    if (!size || size > kTransferBytes || !cache_enabled_ ||
        size > kResidentBytes - position) return ReadViewStatus::NotCacheable;
    if (const auto* data = resident_read(offset, size)) {
      ++read_hits_;
      output = data;
      return ReadViewStatus::Ready;
    }
    if (!ensure_resident()) return ReadViewStatus::NotCacheable;
    const auto edges = resident_edges(offset, size);
    // read_bytes may fill a prefix before reporting an I/O or digest failure.
    // Forget every overwritten slot before that operation and publish exact
    // valid intervals only after all bytes have been verified successfully.
    invalidate_resident(offset, size);
    try {
      ++backend_reads_;
      if (!volume().read_bytes(offset, resident_.get() + position, size))
        return ReadViewStatus::Unavailable;
      restore_resident_edges(edges);
      publish_resident(offset, size);
      output = resident_.get() + position;
      return ReadViewStatus::Ready;
    } catch (const std::exception&) {
      return ReadViewStatus::Unavailable;
    }
#else
    (void)size;
    return ReadViewStatus::NotCacheable;
#endif
  }

  // Snapshot one upload directly into a bounded cache window. The reader must
  // fill exactly size bytes, return true only after success, and must not call
  // back into this VRAM object. No cache tag becomes visible until the existing
  // QSSD transaction (including fsync) commits. Reader/commit failures leave
  // authoritative backing unchanged and the overwritten cache slots invalid.
  template<class Reader>
  WriteViewStatus write_from(std::uint64_t offset, std::size_t size, Reader&& reader,DmaDigests* work=nullptr) {
    if (!valid_range(offset, size) || size > kTransferBytes - offset % kPageBytes)
      return WriteViewStatus::InvalidRange;
    if (!size) return WriteViewStatus::Complete;
#if REVERSE_WINDOWS_GPU_WRITE_VIEW
    const auto position = std::size_t(offset % kResidentBytes);
    if (!cache_enabled_ || size > kResidentBytes - position || !ensure_resident())
      return WriteViewStatus::NotCacheable;
    const auto edges = resident_edges(offset, size);
    invalidate_resident(offset, size);
    try {
      auto* data = resident_.get() + position;
      if (!reader(data, size)) return WriteViewStatus::Unavailable;
      if (!volume().write_video(offset, size, data, work)) return WriteViewStatus::Unavailable;
      last_pattern_.reset();
      restore_resident_edges(edges);
      publish_resident(offset, size);
      return WriteViewStatus::Complete;
    } catch (const std::exception&) {
      return WriteViewStatus::Unavailable;
    }
#else
    (void)reader; (void)work;
    return WriteViewStatus::NotCacheable;
#endif
  }

  Result read(std::uint64_t offset, std::uint8_t* target, std::size_t size) {
    if (!valid_range(offset, size) || (!target && size)) return Result::InvalidRange;
    if (!size) return Result::Complete;
    if (overlaps_resident(target, size)) return read_aliased_target(offset, target, size, false);
    try {
      if (const auto* data = resident_read(offset, size)) {
        ++read_hits_;
        copy_payload(target, data, size);
        return Result::Complete;
      }
      ++backend_reads_;
      if (!volume().read_bytes(offset, target, size)) return Result::Unavailable;
      update_resident(offset, target, size);
      return Result::Complete;
    } catch (const std::exception&) {
      return Result::Unavailable;
    }
  }

  // The VM serializes reads and writes to its VRAM volume. A draw copies
  // geometry to the renderer before completing the CPU staging fence.
  Result read_draw(std::uint64_t offset, std::uint8_t* target, std::size_t size) {
    if (!valid_range(offset, size) || (!target && size)) return Result::InvalidRange;
    if (!size) return Result::Complete;
    if (overlaps_resident(target, size)) return read_aliased_target(offset, target, size, true);
    const auto first = offset / kPageBytes;
    const auto count = (offset + size - 1) / kPageBytes - first + 1;
    if (!cache_enabled_ || count > kDrawResidentPages) return read(offset, target, size);
    try {
      auto& disk = volume();
      std::array<std::uint64_t, kDrawResidentPages> versions;
      if (!disk.block_versions(first, count, versions.data())) return Result::Unavailable;
      if (!draw_) draw_ = std::make_unique<DrawCache>();
      auto& cache = *draw_;
      cache.requests.clear();
      for (std::uint32_t index = 0; index < count; ++index)
        cache.requests.push_back({index, {first + index, versions[index]}});
      const auto* frame = cache.residency.prepare_frame(cache.requests, cache.fence, cache.fence + 1);
      if (!frame) return read(offset, target, size);
      for (const auto& upload : frame->uploads) {
        auto* page = cache.bytes.data() + upload.slot * kPageBytes;
        const auto address = upload.page.page * kPageBytes;
        if (const auto* bytes = resident_read(address, kPageBytes)) {
          copy_payload(page, bytes, kPageBytes);
        } else if (!disk.read_bytes(address, page, kPageBytes)) {
          for (const auto& pending : frame->uploads) cache.valid.reset(pending.slot);
          cache.residency.discard_frame(false);
          return Result::Unavailable;
        }
      }
      for (const auto& binding : frame->bindings) {
        const auto address = binding.page.page * kPageBytes;
        const auto start = std::max(offset, address);
        const auto end = std::min(offset + size, address + kPageBytes);
        copy_payload(target + (start - offset),
                    cache.bytes.data() + binding.slot * kPageBytes + (start - address), end - start);
      }
      const auto uploaded = frame->uploads.size();
      for (const auto& upload : frame->uploads) cache.valid.set(upload.slot);
      cache.residency.submit_frame();
      ++cache.fence;
      draw_page_uploads_ += uploaded;
      draw_page_reuses_ += count - uploaded;
      return Result::Complete;
    } catch (const std::exception&) {
      draw_.reset();
      return read(offset, target, size);
    }
  }

  Result write(std::uint64_t offset, const std::uint8_t* source, std::size_t size,DmaDigests* work=nullptr) {
    if (!valid_range(offset, size) || size > kTransferBytes - offset % kPageBytes ||
        (!source && size)) return Result::InvalidRange;
    if (!size) return Result::Complete;
    try {
      if (!volume().write_video(offset, size, source, work)) return Result::Unavailable;
      last_pattern_.reset();
      update_resident(offset, source, size);
      return Result::Complete;
    } catch (const std::exception&) {
      return Result::Unavailable;
    }
  }

  // A compact upload has exactly the normal durable backing. Discard
  // overlapping cache tags only after commit. The last complete interval
  // may answer a later download even if QRAM has since been overwritten.
  Result write_pattern(std::uint64_t offset,std::size_t size,
                       std::shared_ptr<const RepeatingPage> value) {
    if (!value || !size || offset%kPageBytes || size%kPageBytes ||
        !valid_range(offset,size) || size>kTransferBytes) return Result::InvalidRange;
    try {
      if (!volume().write_repeated(offset,size,*value)) return Result::Unavailable;
    } catch(const std::exception&) { return Result::Unavailable; }
    invalidate_resident(offset,size,true);
    last_begin_=offset; last_end_=offset+size; last_pattern_=cache_enabled_?std::move(value):nullptr;
    return Result::Complete;
  }
  std::shared_ptr<const RepeatingPage> pattern_at(std::uint64_t offset,std::size_t size) const noexcept {
    if (!last_pattern_ || offset<last_begin_ || offset>=last_end_ || size>last_end_-offset ||
        !size || offset%kPageBytes || size%kPageBytes) return {};
    return last_pattern_;
  }

  void reset() noexcept {
    last_pattern_.reset();
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
    bus_stats_ = {};
#endif
    resident_.reset();
    resident_pages_ = 0;
    cached_bytes_ = read_hits_ = backend_reads_ = 0;
    draw_.reset();
    draw_page_uploads_ = draw_page_reuses_ = 0;
  }

  void set_cache_enabled(bool enabled) noexcept {
    cache_enabled_ = enabled;
    if (!enabled) {
      last_pattern_.reset();
      resident_.reset();
      resident_pages_ = cached_bytes_ = 0;
      draw_.reset();
    }
  }

  static constexpr bool bus512_compiled() noexcept {
    return REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512 != 0;
  }
  void set_bus512_enabled(bool enabled) noexcept {
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
    bus512_enabled_ = enabled;
#else
    (void)enabled;
#endif
  }
  bool bus512_enabled() const noexcept {
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
    return bus512_enabled_;
#else
    return false;
#endif
  }
  const vram_bus::Stats& bus_stats() const noexcept {
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
    return bus_stats_;
#else
    static constexpr vram_bus::Stats disabled{};
    return disabled;
#endif
  }

  std::size_t resident_bytes() const noexcept { return resident_pages_ * kPageBytes + draw_resident_bytes(); }
  std::size_t draw_resident_bytes() const noexcept { return draw_ ? draw_->valid.count() * kPageBytes : 0; }
  std::size_t cached_payload_bytes() const noexcept { return cached_bytes_; }
  std::size_t cache_reserved_bytes() const noexcept {
    return (resident_ ? kResidentBytes : 0) + (draw_ ? kDrawResidentBytes : 0);
  }
  std::uint64_t read_hits() const noexcept { return read_hits_; }
  std::uint64_t backend_reads() const noexcept { return backend_reads_; }
  std::uint64_t draw_page_uploads() const noexcept { return draw_page_uploads_; }
  std::uint64_t draw_page_reuses() const noexcept { return draw_page_reuses_; }
  QssdDisk::ParallelIoStats parallel_io_stats() const noexcept {
    return disk_ ? disk_->parallel_io_stats() : QssdDisk::ParallelIoStats{};
  }
  std::uint64_t commits() const { return disk_ ? disk_->stats().commits : 0; }

  std::uint64_t journal_bytes() const {
    return disk_ ? disk_->stats().physical_bytes : 0;
  }

 private:
  struct DrawCache {
    xgpu::GraphicsPageResidency residency{kDrawResidentPages};
    std::array<std::uint8_t, kDrawResidentBytes> bytes;
    std::bitset<kDrawResidentPages> valid;
    std::vector<xgpu::GraphicsPageRequest> requests;
    std::uint64_t fence = 0;
  };
  std::filesystem::path path_;
  std::shared_ptr<SmpWorkers> bulk_workers_;
  std::unique_ptr<QssdDisk> disk_;
  std::shared_ptr<const RepeatingPage> last_pattern_;
  std::uint64_t last_begin_=0,last_end_=0;
  std::unique_ptr<std::uint8_t[]> resident_;
  struct CachedPage {
    std::uint64_t address = kBytes;
    std::uint16_t begin = 0, end = 0;
  };
  std::array<CachedPage, kResidentBytes / kPageBytes> tags_{};
  std::size_t resident_pages_ = 0, cached_bytes_ = 0;
  std::uint64_t read_hits_ = 0, backend_reads_ = 0;
  std::unique_ptr<DrawCache> draw_;
  std::uint64_t draw_page_uploads_ = 0, draw_page_reuses_ = 0;
  bool cache_enabled_ = true;
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
  // The experiment needs both a build opt-in and a runtime opt-in. Host
  // controls showed no resident-read benefit, including a cost when disabled.
  bool bus512_enabled_ = false;
  vram_bus::Stats bus_stats_;
#endif

  void copy_payload(std::uint8_t* target, const std::uint8_t* source, std::size_t bytes) noexcept {
#if REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512
    // Both runtime policies account calls and logical bytes. Previously only
    // the enabled policy paid for Stats, confounding its copy comparison.
    vram_bus::transfer(target, source, bytes, bus_stats_, bus512_enabled_);
#else
    // The default build retains exactly the original copy: no transport
    // selector, experimental object state or counters on the payload path.
    // PCIe DMA accounting remains independent of this optional experiment.
    std::memcpy(target, source, bytes);
#endif
  }

  QssdDisk& volume() {
    if (!disk_) {
      try {
        disk_ = std::make_unique<QssdDisk>(path_, QssdDisk::Access::ReadWrite, bulk_workers_);
      } catch (const std::system_error& error) {
        if (error.code() != std::errc::no_such_file_or_directory) throw;
        try {
          QssdDisk::create_bytes(path_, kBytes);
        } catch (const std::system_error& create_error) {
          if (create_error.code() != std::errc::file_exists) throw;
        }
        disk_ = std::make_unique<QssdDisk>(path_, QssdDisk::Access::ReadWrite, bulk_workers_);
      }
      // Early C08 volumes rounded the file capacity to 112 GiB. All commands
      // still enforce the public 120,000,000,000-byte boundary.
      if (disk_->bytes() != kBytes && disk_->bytes() != kLegacyBackingBytes) {
        disk_.reset();
        throw std::runtime_error("Capacidad incompatible del respaldo de VRAM.");
      }
    }
    return *disk_;
  }

  bool resident_range(std::uint64_t offset, std::size_t position, std::size_t size) const noexcept {
    if (!resident_ || size > kResidentBytes - position) return false;
    auto page = offset - offset % kPageBytes;
    const auto end = offset + size;
    const auto last = (position + size - 1) / kPageBytes;
    for (auto index = position / kPageBytes; index <= last; ++index, page += kPageBytes) {
      const auto& tag = tags_[index];
      if (tag.address != page || std::max(offset, page) < page + tag.begin ||
          std::min(end, page + kPageBytes) > page + tag.end) return false;
    }
    return true;
  }

  bool ensure_resident() noexcept {
    if (resident_) return true;
    resident_.reset(new (std::nothrow) std::uint8_t[kResidentBytes]);
    if (!resident_) return false;
    tags_.fill({});
    resident_pages_ = cached_bytes_ = 0;
    return true;
  }

  struct ResidentEdges {
    CachedPage first, last;
  };

  ResidentEdges resident_edges(std::uint64_t offset, std::size_t size) const noexcept {
    ResidentEdges result;
    const auto first = offset - offset % kPageBytes;
    const auto last_byte = offset + size - 1;
    const auto last = last_byte - last_byte % kPageBytes;
    if (offset % kPageBytes) {
      const auto& tag = tags_[std::size_t(first % kResidentBytes) / kPageBytes];
      if (tag.address == first) result.first = tag;
    }
    if ((offset + size) % kPageBytes && (last != first || result.first.address == kBytes)) {
      const auto& tag = tags_[std::size_t(last % kResidentBytes) / kPageBytes];
      if (tag.address == last) result.last = tag;
    }
    return result;
  }

  void restore_resident_edges(const ResidentEdges& edges) noexcept {
    // Successful I/O changes only its exact requested bytes. Known bytes
    // outside a partial boundary stay valid; restoring these two tags avoids
    // turning a one-byte upload into a cache miss for the rest of its page.
    for (const auto& previous : {edges.first, edges.last}) {
      if (previous.address == kBytes) continue;
      auto& tag = tags_[std::size_t(previous.address % kResidentBytes) / kPageBytes];
      tag = previous;
      ++resident_pages_;
      cached_bytes_ += tag.end - tag.begin;
    }
  }

  bool overlaps_resident(const void* data, std::size_t size) const noexcept {
    if (!resident_ || !size) return false;
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    const auto cache = reinterpret_cast<std::uintptr_t>(resident_.get());
    return address >= cache ? address - cache < kResidentBytes : cache - address < size;
  }

  Result read_aliased_target(std::uint64_t offset, std::uint8_t* target,
                             std::size_t size, bool draw) {
    const auto address = reinterpret_cast<std::uintptr_t>(target);
    const auto cache = reinterpret_cast<std::uintptr_t>(resident_.get());
    if (address < cache || address - cache >= kResidentBytes ||
        size > kResidentBytes - (address - cache)) return Result::InvalidRange;
    const auto position = std::size_t(address - cache);
    try {
      // Even a cache-hit read can overlap its destination or evict that slot
      // while obtaining another logical page. Snapshot every requested source
      // byte before changing the borrowed destination. Containment above
      // bounds this exceptional allocation to the existing cache capacity.
      std::vector<std::uint8_t> snapshot(size);
      const auto result = draw ? read_draw(offset, snapshot.data(), size)
                               : read(offset, snapshot.data(), size);
      if (result != Result::Complete) return result;
      // The caller's physical destination may currently be tagged for an
      // unrelated logical page. Any such tag is invalid after this raw copy.
      invalidate_resident(position, size);
      std::memcpy(target, snapshot.data(), size);
      return Result::Complete;
    } catch (const std::exception&) {
      return Result::Unavailable;
    }
  }

  void invalidate_resident(std::uint64_t offset, std::size_t size,
                           bool matching_address_only = false) noexcept {
    if (!resident_) return;
    while (size) {
      const auto inside = std::size_t(offset % kPageBytes);
      const auto count = std::min(size, kPageBytes - inside);
      const auto page = offset - inside;
      auto& tag = tags_[std::size_t(page % kResidentBytes) / kPageBytes];
      if (tag.address != kBytes && (!matching_address_only || tag.address == page)) {
        --resident_pages_;
        cached_bytes_ -= tag.end - tag.begin;
        tag = {};
      }
      offset += count;
      size -= count;
    }
  }

  void publish_resident(std::uint64_t offset, std::size_t size) noexcept {
    while (size) {
      const auto inside = std::size_t(offset % kPageBytes);
      const auto count = std::min(size, kPageBytes - inside);
      const auto page = offset - inside;
      auto& tag = tags_[std::size_t(page % kResidentBytes) / kPageBytes];
      if (tag.address == kBytes) ++resident_pages_;
      cached_bytes_ -= tag.end - tag.begin;
      const auto end = std::uint16_t(inside + count);
      if (tag.address == page && inside <= tag.end && end >= tag.begin) {
        tag.begin = std::min(tag.begin, std::uint16_t(inside));
        tag.end = std::max(tag.end, end);
      } else {
        tag = {page, std::uint16_t(inside), end};
      }
      cached_bytes_ += tag.end - tag.begin;
      offset += count;
      size -= count;
    }
  }

  void update_resident(std::uint64_t offset, const std::uint8_t* source, std::size_t size) noexcept {
    if (!cache_enabled_) return;
    if (!ensure_resident()) return;
    if (overlaps_resident(source, size)) {
      // A caller may write a borrowed resident view elsewhere in VRAM. The
      // durable write consumed the complete source before arriving here.
      // Avoid in-place/ring-wrapping copies that could destroy a later source
      // fragment: retain source bytes and invalidate changed logical pages.
      invalidate_resident(offset, size, true);
      return;
    }
#if REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY
    // Metadata remains per page; payload movement follows contiguous host
    // cache ranges. A large upload no longer invokes the mover once per page.
    const auto original_offset = offset;
    const auto original_size = size;
    const auto* original_source = source;
#endif
    while (size) {
      const auto inside = std::size_t(offset % kPageBytes);
      const auto count = std::min(size, kPageBytes - inside);
      const auto page = offset - inside;
      const auto index = std::size_t(page % kResidentBytes);
      auto& tag = tags_[index / kPageBytes];
      if (tag.address == kBytes) ++resident_pages_;
      cached_bytes_ -= tag.end - tag.begin;
      const auto end = std::uint16_t(inside + count);
      // Keep one known interval per slot. Disjoint bytes stay authoritative on
      // qSSD until requested. Never mark the gap or an aliased page as valid.
      if (tag.address == page && inside <= tag.end && end >= tag.begin) {
        tag.begin = std::min(tag.begin, std::uint16_t(inside));
        tag.end = std::max(tag.end, end);
      } else {
        tag = {page, std::uint16_t(inside), end};
      }
      cached_bytes_ += tag.end - tag.begin;
#if !REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY
      copy_payload(resident_.get() + index + inside, source, count);
#endif
      offset += count;
      source += count;
      size -= count;
    }
#if REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY
    auto position = std::size_t(original_offset % kResidentBytes);
    auto remaining = original_size;
    auto* input = original_source;
    while (remaining) {
      const auto count = std::min(remaining, kResidentBytes - position);
      copy_payload(resident_.get() + position, input, count);
      input += count;
      remaining -= count;
      position = 0;
    }
#endif
  }
};

} // namespace reverse_windows
