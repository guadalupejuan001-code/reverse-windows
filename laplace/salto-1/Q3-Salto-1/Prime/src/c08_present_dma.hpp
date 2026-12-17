#pragma once
#include "c08_present_dma.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace reverse_windows {

// Parse an owned descriptor snapshot before any payload read or display write.
// The resulting plan is bounded by 16 MiB payload and 64 KiB metadata.
struct C08PresentPlan {
  struct Span { std::uint64_t address; std::size_t output, bytes; };
  struct Rect { RwGpuPresentRect rect; std::size_t payload; };
  std::vector<Span> spans;
  std::vector<Rect> rectangles;
  std::size_t bytes = 0;

  template<class ValidRam>
  bool prepare(const std::uint8_t* descriptor, std::size_t size,
               unsigned width, unsigned height, ValidRam&& valid_ram) {
    spans.clear(); rectangles.clear(); bytes = 0;
    if (!descriptor || size < sizeof(RwGpuPresentRam) || size > RWGPU_PRESENT_RAM_DESCRIPTOR_BYTES)
      return false;
    RwGpuPresentRam job{};
    std::memcpy(&job, descriptor, sizeof(job));
    if (job.version != RWGPU_PRESENT_RAM_VERSION || job.flags || job.reserved ||
        job.width != width || job.height != height || !width || !height ||
        width > RWGPU_MAX_WIDTH || height > RWGPU_MAX_HEIGHT || job.pitch < width * 4 ||
        (job.pitch & 3U) || std::uint64_t(job.pitch) * height != job.surface_bytes ||
        job.surface_bytes > RWGPU_SCANOUT_BAR_BYTES || job.first_page_offset >= RWGPU_PAGE_BYTES ||
        job.pages != (std::uint64_t(job.first_page_offset) + job.surface_bytes + RWGPU_PAGE_BYTES - 1) / RWGPU_PAGE_BYTES ||
        rwgpu_present_ram_descriptor_bytes(job.pages, job.rects) != size)
      return false;
    const auto page_address = [&](std::size_t index) {
      std::uint64_t address = 0;
      std::memcpy(&address, descriptor + sizeof(job) + index * sizeof(address), sizeof(address));
      return address;
    };
    // Even unused pages must belong to ordinary guest RAM. Exclude MMIO,
    // ROM, device apertures, overflow, and incomplete backing before reading.
    for (std::size_t page = 0; page < job.pages; ++page) {
      const auto address = page_address(page);
      const auto begin = page ? 0U : job.first_page_offset;
      const auto extent = std::min<std::uint64_t>(RWGPU_PAGE_BYTES,
          std::uint64_t(job.first_page_offset) + job.surface_bytes - page * RWGPU_PAGE_BYTES);
      if ((address & (RWGPU_PAGE_BYTES - 1U)) || address > UINT64_MAX - RWGPU_PAGE_BYTES ||
          !valid_ram(address + begin, std::size_t(extent - begin))) return false;
    }
    const auto rect_base = sizeof(job) + job.pages * sizeof(std::uint64_t);
    for (std::size_t i = 0; i < job.rects; ++i) {
      RwGpuPresentRect rect{};
      std::memcpy(&rect, descriptor + rect_base + i * sizeof(rect), sizeof(rect));
      if (!rect.width || !rect.height || rect.x >= width || rect.y >= height ||
          rect.width > width - rect.x || rect.height > height - rect.y) return false;
      const auto length = std::size_t(rect.width) * rect.height * 4;
      if (length > job.surface_bytes - bytes) return false;
      rectangles.push_back({rect, bytes});
      bytes += length;
    }
    const auto append = [&](std::size_t offset, std::size_t count, std::size_t output) {
      offset += job.first_page_offset;
      while (count) {
        const auto inside = offset % RWGPU_PAGE_BYTES;
        const auto length = std::min(count, RWGPU_PAGE_BYTES - inside);
        const auto address = page_address(offset / RWGPU_PAGE_BYTES) + inside;
        // Physically adjacent pages and adjacent dirty rows become one RAM
        // read. Scattered pages remain exact separate ranges.
        if (!spans.empty() && spans.back().address + spans.back().bytes == address &&
            spans.back().output + spans.back().bytes == output) {
          spans.back().bytes += length;
        } else {
          spans.push_back({address, output, length});
        }
        count -= length; offset += length; output += length;
      }
    };
    for (const auto& item : rectangles) {
      const auto& rect = item.rect;
      auto output = item.payload;
      for (std::size_t y = rect.y; y < std::size_t(rect.y) + rect.height; ++y) {
        const auto length = std::size_t(rect.width) * 4;
        append(y * job.pitch + std::size_t(rect.x) * 4, length, output);
        output += length;
      }
    }
    return true;
  }
};

} // namespace reverse_windows
