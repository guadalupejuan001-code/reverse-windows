#include "c06_motherboard.hpp"
#include "guest_vbe_fabric.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
using cosmic_pc::PcMachine;
using reverse_windows::GuestVbeFabric;
using reverse_windows::PcMotherboardC06;
constexpr unsigned width = 640, height = 480, bytes = width * height * 4;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

void apply(const std::vector<std::uint32_t>& packet, std::vector<std::uint32_t>& output) {
  if (packet.empty()) return;
  std::size_t at = 1;
  for (unsigned n = 0; n < packet[0]; ++n) {
    check(at + 4 <= packet.size(), "truncated packet header");
    const auto x = packet[at++], y = packet[at++], w = packet[at++], h = packet[at++];
    check(w && h && x < width && y < height && w <= width - x && h <= height - y,
          "packet outside display");
    check(std::size_t(w) * h <= packet.size() - at, "truncated packet pixels");
    for (unsigned row = 0; row < h; ++row) {
      std::copy_n(packet.data() + at, w, output.data() + (y + row) * width + x);
      at += w;
    }
  }
  check(at == packet.size(), "trailing packet data");
}

void verify(const std::filesystem::path& path) {
  PcMachine pc(PcMachine::high_ram_address_space(64ULL << 30, true), 64U << 20);
  pc.boot_graphics_demo(width, height);
  pc.enable_boot_acceleration();
  PcMotherboardC06 board(pc, nullptr, {}, 0, path);
  for (unsigned i = 0; i < 32 && !pc.cpu.halted && !pc.cpu.fault; ++i) pc.run(50000);
  check(!pc.cpu.fault && pc.cpu.halted && pc.video_info().width == width, "x86 VBE fixture failed");
  auto* gpu = board.attached_gpu();
  check(gpu, "C08 absent");
  auto& cpu = pc.cpu;
  const auto config = [&](unsigned value) {
    check(cpu.out_hook(0xcf8, 4, 0x80000000U | (3U << 11) | 4), "PCI select");
    check(cpu.out_hook(0xcfc, 4, value), "PCI command");
  };
  config(6);
  const auto reg = [&](unsigned offset) { return cpu.read32(RWGPU_BAR_DEFAULT + offset); };
  const auto put = [&](unsigned offset, unsigned value) { cpu.write32(RWGPU_BAR_DEFAULT + offset, value); };
  const auto command = [&](unsigned op, std::uint64_t source = 0, std::uint64_t destination = 0,
                           std::uint64_t count = 0) {
    put(RWGPU_REG_OFFSET_LO, std::uint32_t(source));
    put(RWGPU_REG_OFFSET_HI, std::uint32_t(source >> 32));
    put(RWGPU_REG_AUX_LO, std::uint32_t(destination));
    put(RWGPU_REG_AUX_HI, std::uint32_t(destination >> 32));
    put(RWGPU_REG_LENGTH, std::uint32_t(count));
    put(RWGPU_REG_LENGTH_HI, std::uint32_t(count >> 32));
    auto ticket = reg(RWGPU_REG_COMPLETED) + 1;
    if (!ticket) ticket = 1;
    put(RWGPU_REG_TICKET, ticket);
    put(RWGPU_REG_DOORBELL, op);
    check(reg(RWGPU_REG_COMPLETED) == ticket, "command did not complete");
    return reg(RWGPU_REG_STATUS);
  };
  check((reg(RWGPU_REG_CAPS) & RWGPU_CAP_SCANOUT) && reg(RWGPU_REG_MODE_PITCH) == width * 4 &&
        reg(RWGPU_REG_SCANOUT_FORMAT) == RWGPU_SCANOUT_BGRX8888, "scanout capability/mode");
  put(RWGPU_REG_WIDTH, width); put(RWGPU_REG_HEIGHT, height);
  check(command(RWGPU_PRESENT_VRAM, 0, 0, bytes) == RWGPU_UNAVAILABLE, "present without owner");
  check(command(RWGPU_DISPLAY_ACQUIRE, 1) == RWGPU_INVALID && !gpu->active_scanout(), "invalid acquire changes owner");
  GuestVbeFabric fabric(pc);
  std::vector<std::uint32_t> output(width * height), boot(width * height);
  apply(fabric.capture(width, height), boot);
  check(command(RWGPU_DISPLAY_ACQUIRE) == RWGPU_OK && gpu->active_scanout(), "acquire failed");
  apply(fabric.capture(width, height, gpu->active_scanout()), output);
  check(output == boot, "acquisition did not preserve the current GOP picture");
  check(command(RWGPU_DISPLAY_ACQUIRE) == RWGPU_OK && !fabric.pending(gpu->active_scanout()), "idempotent acquire");

  const auto boot_pixel = cpu.read32(pc.video_info().physical_address);
  cpu.write32(RWGPU_SCANOUT_BAR_DEFAULT, 0x00123456);
  check(cpu.read32(pc.video_info().physical_address) == boot_pixel, "C08 overwrote GOP");
  check(cpu.read32(RWGPU_SCANOUT_BAR_DEFAULT) == 0x00123456, "C08 BAR readback");
  apply(fabric.capture(width, height, gpu->active_scanout()), output);
  check(output[0] == 0xff123456, "MMIO pixel did not reach capture");
  cpu.write32(pc.video_info().physical_address, 0x00654321);
  check(cpu.read32(RWGPU_SCANOUT_BAR_DEFAULT) == 0x00123456 && !fabric.pending(gpu->active_scanout()),
        "BasicDisplay stores contaminated or dirtied the C08 display");

  // Every byte lane, page crossing and arbitrary alpha must match a full-frame oracle.
  std::vector<std::uint8_t> oracle(bytes);
  check(gpu->active_scanout()->read(0, oracle.data(), oracle.size()) == bytes, "snapshot C08");
  std::mt19937 random(0xc083);
  for (unsigned iteration = 0; iteration < 500; ++iteration) {
    const auto offset = random() % bytes;
    const auto value = std::uint8_t(random());
    cpu.write8(RWGPU_SCANOUT_BAR_DEFAULT + offset, value);
    oracle[offset] = value;
    if (iteration % 25 == 0) apply(fabric.capture(width, height, gpu->active_scanout()), output);
  }
  apply(fabric.capture(width, height, gpu->active_scanout()), output);
  for (unsigned i = 0; i < output.size(); ++i) {
    const auto* p = oracle.data() + 4 * i;
    check(output[i] == (0xff000000U | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[1]) << 8) | p[0]),
          "dirty capture differs from full-frame oracle");
  }
  cpu.write32(RWGPU_SCANOUT_BAR_DEFAULT + bytes, 0);
  check(!fabric.pending(gpu->active_scanout()) && cpu.read32(RWGPU_SCANOUT_BAR_DEFAULT + bytes) == UINT32_MAX,
        "invisible BAR tail changed the display");

  // A resource can move from guest RAM through sparse VRAM to the visible C08 output.
  constexpr std::uint64_t vram = UINT64_C(0x1900000000), source = 0x200000;
  for (unsigned i = 0; i < bytes; ++i) oracle[i] = std::uint8_t((i * 13) ^ (i >> 11));
  cpu.memory.write_block(source, oracle.data(), oracle.size());
  check(command(RWGPU_UPLOAD, source, vram, bytes) == RWGPU_OK, "upload failed");
  check(command(RWGPU_PRESENT_VRAM, vram, 1, bytes) == RWGPU_INVALID, "present reserved field accepted");
  check(command(RWGPU_PRESENT_VRAM, RWGPU_LOGICAL_BYTES - bytes + 1, 0, bytes) == RWGPU_INVALID,
        "out-of-range VRAM present accepted");
  check(!fabric.pending(gpu->active_scanout()), "invalid present modified image");
  put(RWGPU_REG_WIDTH, width + 1);
  check(command(RWGPU_PRESENT_VRAM, vram, 0, bytes) == RWGPU_INVALID, "mismatching display mode accepted");
  put(RWGPU_REG_WIDTH, width);
  check(command(RWGPU_PRESENT_VRAM, vram, 0, bytes) == RWGPU_OK && reg(RWGPU_REG_RESULT_LO) == bytes,
        "VRAM presentation failed");
  apply(fabric.capture(width, height, gpu->active_scanout()), output);
  for (unsigned i = 0; i < output.size(); ++i) {
    const auto* p = oracle.data() + 4 * i;
    check(output[i] == (0xff000000U | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[1]) << 8) | p[0]),
          "VRAM presentation pixel mismatch");
  }
  check(command(RWGPU_DISPLAY_RELEASE, 0, 0, 1) == RWGPU_INVALID && gpu->active_scanout(), "invalid release");
  check(command(RWGPU_DISPLAY_RELEASE) == RWGPU_OK && !gpu->active_scanout() && fabric.pending(), "release failed");
  apply(fabric.capture(width, height), output);
  check(output[0] == 0xff654321, "release did not restore the current firmware framebuffer");
  check(command(RWGPU_DISPLAY_ACQUIRE) == RWGPU_OK, "reacquire failed");
  apply(fabric.capture(width, height, gpu->active_scanout()), output);
  config(0);
  check(!gpu->active_scanout() && fabric.pending(), "PCI memory disable retained display ownership");
  apply(fabric.capture(width, height), output);
  std::ostringstream stats; gpu->write_json(stats);
  check(stats.str().find("\"vram_presentations\":1") != std::string::npos, "presentation evidence missing");
  std::cout << "PRIME_GPU_DISPLAY_PASS acquire=2 release=2 independent_gop=1 dirty_oracle=1 vram_present=1\n";
}
}

int main() {
  const auto path = std::filesystem::temp_directory_path() /
      ("prime-display-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".rqvd");
  try {
    verify(path);
    std::filesystem::remove(path);
    return 0;
  } catch (const std::exception& error) {
    std::filesystem::remove(path);
    std::cerr << "PRIME_GPU_DISPLAY_FAIL " << error.what() << '\n';
    return 1;
  }
}
