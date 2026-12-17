#include "c08_guest_gpu.hpp"
#include "../guest/windows/prime_display_dma.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void damage_contract() {
  PrimeDisplayDamage damage{};
  RwGpuPresentRect rects[RWGPU_PRESENT_RAM_MAX_RECTS]{};
  std::mt19937 random(0xc08329);
  for (unsigned iteration = 0; iteration < 100; ++iteration) {
    prime_display_damage_reset(&damage);
    for (unsigned row = 0; row < RWGPU_MAX_HEIGHT; ++row) {
      if (random() % 3 == 0) continue;
      const unsigned left = random() % 100, right = left + 1 + random() % 100;
      prime_display_damage_row(&damage, left, row, nullptr, (right - left) * 4);
    }
    const auto count = prime_display_damage_rectangles(&damage, RWGPU_MAX_HEIGHT, rects,
        RWGPU_PRESENT_RAM_MAX_RECTS);
    check(count && count <= RWGPU_PRESENT_RAM_MAX_RECTS, "unbounded dirty metadata");
    for (unsigned row = 0; row < RWGPU_MAX_HEIGHT; ++row) {
      if (!damage.right[row]) continue;
      bool covered = false;
      for (unsigned i = 0; i < count; ++i) {
        const auto& r = rects[i];
        check(r.width && r.height && r.x + r.width <= 200 && r.y + r.height <= RWGPU_MAX_HEIGHT,
            "invalid dirty rectangle");
        if (r.y <= row && row < r.y + r.height && r.x <= damage.left[row] &&
            r.x + r.width >= damage.right[row]) covered = true;
      }
      check(covered, "dirty row omitted from descriptor");
    }
  }
  prime_display_damage_reset(&damage);
  for (unsigned row = 10; row < 200; ++row)
    prime_display_damage_row(&damage, 3, row, nullptr, 36);
  check(prime_display_damage_rectangles(&damage, RWGPU_MAX_HEIGHT, rects, 256) == 1 &&
      rects[0].x == 3 && rects[0].y == 10 && rects[0].width == 9 && rects[0].height == 190,
      "equal dirty rows did not coalesce");
}

void integration(const std::filesystem::path& path) {
  constexpr unsigned width = 640, height = 480, pitch = width * 4, bytes = pitch * height;
  constexpr unsigned first_offset = 61;
  constexpr std::uint64_t descriptor_address = 0x300000;
  cosmic_pc::PcMachine pc(cosmic_pc::PcMachine::high_ram_address_space(64ULL << 30, true), 64U << 20);
  pc.boot_graphics_demo(width, height); pc.enable_boot_acceleration();
  for (unsigned i = 0; i < 32 && !pc.cpu.halted && !pc.cpu.fault; ++i) pc.run(50000);
  check(!pc.cpu.fault && pc.cpu.halted, "display fixture failed");
  reverse_windows::GuestGpuC08 gpu(pc, path);
  gpu.reset(); gpu.config_write(4, 2, 6);
  const auto read = [&](unsigned reg) { return gpu.read32(RWGPU_BAR_DEFAULT + reg); };
  const auto put = [&](unsigned reg, unsigned value) { check(gpu.write32(RWGPU_BAR_DEFAULT + reg, value), "MMIO write"); };
  const auto command = [&](unsigned op, std::uint64_t address, std::size_t count, unsigned auxiliary = 0) {
    put(RWGPU_REG_OFFSET_LO, unsigned(address)); put(RWGPU_REG_OFFSET_HI, unsigned(address >> 32));
    put(RWGPU_REG_AUX_LO, auxiliary); put(RWGPU_REG_AUX_HI, 0);
    put(RWGPU_REG_LENGTH, unsigned(count)); put(RWGPU_REG_LENGTH_HI, 0);
    auto ticket = read(RWGPU_REG_COMPLETED) + 1; if (!ticket) ticket = 1;
    put(RWGPU_REG_TICKET, ticket); put(RWGPU_REG_DOORBELL, op);
    check(read(RWGPU_REG_COMPLETED) == ticket, "ticket not completed");
    return read(RWGPU_REG_STATUS);
  };
  check(read(RWGPU_REG_CAPS) & RWGPU_CAP_PRESENT_RAM, "new protocol capability missing");
  check(command(RWGPU_DISPLAY_ACQUIRE, 0, 0) == RWGPU_OK, "display acquire");
  auto* scanout = const_cast<reverse_windows::C08Scanout*>(gpu.active_scanout());
  std::vector<std::uint8_t> expected(bytes), actual(bytes), source(bytes);
  scanout->read(0, expected.data(), bytes); scanout->acknowledge();
  for (unsigned i = 0; i < bytes; ++i) source[i] = std::uint8_t(i * 29 ^ (i >> 7));
  RwGpuPresentRam job{RWGPU_PRESENT_RAM_VERSION, width, height, pitch, bytes, first_offset,
      (first_offset + bytes + RWGPU_PAGE_BYTES - 1) / RWGPU_PAGE_BYTES, 2, 0, 0};
  std::vector<std::uint64_t> pages(job.pages);
  for (unsigned i = 0; i < pages.size(); ++i) {
    pages[i] = 0x400000 + (i / 2) * 0x3000 + (i % 2) * 0x1000;
    const auto begin = i ? 0U : first_offset;
    const auto logical = i * RWGPU_PAGE_BYTES + begin - first_offset;
    const auto count = std::min<std::size_t>(RWGPU_PAGE_BYTES - begin, bytes - logical);
    pc.cpu.memory.write_block(pages[i] + begin, source.data() + logical, count);
  }
  RwGpuPresentRect rectangles[]{{3, 1, 633, 5}, {100, 470, 520, 10}};
  std::vector<std::uint8_t> descriptor(rwgpu_present_ram_descriptor_bytes(job.pages, job.rects));
  const auto rebuild = [&] {
    std::memcpy(descriptor.data(), &job, sizeof(job));
    std::memcpy(descriptor.data() + sizeof(job), pages.data(), pages.size() * sizeof(pages[0]));
    std::memcpy(descriptor.data() + sizeof(job) + pages.size() * sizeof(pages[0]), rectangles, sizeof(rectangles));
    pc.cpu.memory.write_block(descriptor_address, descriptor.data(), descriptor.size());
  };
  rebuild();
  reverse_windows::C08PresentPlan plan;
  check(plan.prepare(descriptor.data(), descriptor.size(), width, height,
      [](std::uint64_t address, std::size_t count) { return address < (16U << 20) && count <= (16U << 20) - address; }),
      "scattered unaligned source rejected");
  std::size_t requested = 0;
  for (const auto& item : plan.rectangles) {
    const auto& r = item.rect;
    for (unsigned y = r.y; y < r.y + r.height; ++y)
      std::copy_n(source.data() + y * pitch + r.x * 4, r.width * 4, expected.data() + y * pitch + r.x * 4);
    requested += r.width * r.height * 4;
  }
  gpu.config_write(4, 2, 2);
  check(command(RWGPU_PRESENT_RAM, descriptor_address, descriptor.size()) == RWGPU_UNAVAILABLE && !scanout->pending(),
      "DMA bypassed bus-master gate");
  gpu.config_write(4, 2, 6);
  check(command(RWGPU_PRESENT_RAM, descriptor_address, descriptor.size()) == RWGPU_OK &&
      read(RWGPU_REG_RESULT_LO) == requested, "scatter/dirty DMA presentation failed");
  scanout->read(0, actual.data(), bytes);
  check(actual == expected, "dirty DMA differs from full-frame oracle");
  scanout->acknowledge();
  const auto rejected = [&] {
    rebuild();
    check(command(RWGPU_PRESENT_RAM, descriptor_address, descriptor.size()) == RWGPU_INVALID, "bad descriptor accepted");
    scanout->read(0, actual.data(), bytes);
    check(actual == expected && !scanout->pending(), "rejected descriptor changed display");
  };
  job.reserved = 1; rejected(); job.reserved = 0;
  job.version = 2; rejected(); job.version = 1;
  job.pitch += 4; rejected(); job.pitch -= 4;
  job.first_page_offset = RWGPU_PAGE_BYTES; rejected(); job.first_page_offset = first_offset;
  job.rects = 0; rejected(); job.rects = 2;
  rectangles[1].width = UINT32_MAX; rejected(); rectangles[1].width = 520;
  const auto saved = pages.back();
  pages.back() = RWGPU_BAR_DEFAULT; rejected();
  pages.back() = UINT64_MAX - 4095; rejected();
  pages.back() = saved + 1; rejected(); pages.back() = saved;
  rebuild();
  check(command(RWGPU_PRESENT_RAM, descriptor_address, descriptor.size() - 1) == RWGPU_INVALID &&
      command(RWGPU_PRESENT_RAM, descriptor_address, descriptor.size(), 1) == RWGPU_INVALID &&
      command(RWGPU_PRESENT_RAM, RWGPU_BAR_DEFAULT, descriptor.size()) == RWGPU_INVALID && !scanout->pending(),
      "metadata size/range/reserved field gate failed");
  std::ostringstream stats; gpu.write_json(stats);
  check(stats.str().find("\"ram_presentations\":1") != std::string::npos &&
      stats.str().find("\"gpu_framebuffer_mmio_writes\":0") != std::string::npos,
      "DMA path fell back to pixel MMIO or missing telemetry");
  // Contiguous source pages and whole rows become a single exact RAM span.
  job.rects = 1; job.first_page_offset = 0; job.pages = (bytes + 4095) / 4096;
  std::vector<std::uint8_t> contiguous(rwgpu_present_ram_descriptor_bytes(job.pages, 1));
  std::memcpy(contiguous.data(), &job, sizeof(job));
  for (unsigned i = 0; i < job.pages; ++i) {
    const std::uint64_t page = 0x400000 + i * 4096;
    std::memcpy(contiguous.data() + sizeof(job) + i * 8, &page, 8);
  }
  const RwGpuPresentRect all{0, 0, width, height};
  std::memcpy(contiguous.data() + sizeof(job) + job.pages * 8, &all, sizeof(all));
  check(plan.prepare(contiguous.data(), contiguous.size(), width, height,
      [](std::uint64_t, std::size_t) { return true; }) && plan.spans.size() == 1 &&
      plan.spans[0].bytes == bytes, "physically contiguous frame not coalesced");
}
} // namespace

int main() {
  const auto directory = std::filesystem::temp_directory_path() /
      ("present-dma-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(directory);
  try {
    damage_contract(); integration(directory / "vram.rqvd");
    std::filesystem::remove_all(directory);
    std::cout << "PRIME_GPU_DMA_PRESENT_PASS scattered=1 unaligned=1 dirty_oracle=1 invalid_atomic=1 coalesced=1 mmio_pixels=0\n";
    return 0;
  } catch (const std::exception& error) {
    std::filesystem::remove_all(directory);
    std::cerr << "PRIME_GPU_DMA_PRESENT_FAIL " << error.what() << '\n';
    return 1;
  }
}
