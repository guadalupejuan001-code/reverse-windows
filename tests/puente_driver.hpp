#pragma once
// Conductor mínimo con el mismo protocolo que el driver virtio_gpu de Linux, para las pruebas.
#include "puente/reverse_gpu.hpp"

#include <cstring>
#include <vector>

namespace puente_prueba {
namespace vgpu = reverse_windows::puente::vgpu;

template <class Gpu, class Ram>
struct Conductor {
  Gpu& gpu;
  Ram& ram;
  std::uint64_t ring, scratch;
  std::uint16_t avail = 0;

  void bring_up(std::uint64_t bar0) {
    auto c8 = [&](unsigned o, std::uint8_t v) { gpu.write(bar0 + o, v); };
    auto c16 = [&](unsigned o, std::uint16_t v) { c8(o, v & 0xff); c8(o + 1, v >> 8); };
    auto c32 = [&](unsigned o, std::uint32_t v) { gpu.write32(bar0 + o, v); };
    auto c64 = [&](unsigned o, std::uint64_t v) { c32(o, std::uint32_t(v)); c32(o + 4, std::uint32_t(v >> 32)); };
    c8(20, 0); c8(20, 3);
    c32(0, 0); const auto f0 = gpu.read32(bar0 + 4);
    c32(0, 1); const auto f1 = gpu.read32(bar0 + 4);
    c32(8, 0); c32(12, f0); c32(8, 1); c32(12, f1);
    c8(20, 3 | 8);
    for (unsigned v = 0; v < 3; ++v) { c32(0x4000 + 16 * v, 0xFEE00000u); c32(0x4000 + 16 * v + 8, 0x40 + v); c32(0x4000 + 16 * v + 12, 0); }
    gpu.config_write(0x9C + 2, 2, 0x8000 | 2);
    for (unsigned q = 0; q < 2; ++q) {
      c16(22, q); c16(24, 64); c16(26, q + 1);
      c64(32, ring + q * 0x10000); c64(40, ring + q * 0x10000 + 0x4000); c64(48, ring + q * 0x10000 + 0x8000);
      c16(28, 1);
    }
    c8(20, 3 | 4 | 8);
  }
  std::vector<std::uint8_t> send(const std::vector<std::uint8_t>& req, std::size_t reply_bytes) {
    const std::uint64_t base = ring, data = scratch, resp = scratch + 0x100000;
    ram.write_block(data, req.data(), req.size());
    auto put = [&](std::uint64_t a, auto v) { ram.write_block(a, reinterpret_cast<const std::uint8_t*>(&v), sizeof v); };
    put(base, data); put(base + 8, std::uint32_t(req.size())); put(base + 12, std::uint16_t(1)); put(base + 14, std::uint16_t(1));
    put(base + 16, resp); put(base + 24, std::uint32_t(reply_bytes)); put(base + 28, std::uint16_t(2)); put(base + 30, std::uint16_t(0));
    put(base + 0x4000 + 4 + 2 * (avail % 64), std::uint16_t(0));
    ++avail;
    put(base + 0x4000 + 2, avail);
    gpu.write32(gpu.bar0() + 0x3000, 0);
    std::vector<std::uint8_t> out(reply_bytes);
    ram.read_block(resp, out.data(), out.size());
    return out;
  }
  static std::vector<std::uint8_t> cmd(std::uint32_t type, std::uint32_t ctx = 0, std::uint32_t flags = 0,
                                       std::uint64_t fence = 0, std::uint8_t ring_idx = 0) {
    std::vector<std::uint8_t> v(24, 0);
    std::memcpy(&v[0], &type, 4); std::memcpy(&v[4], &flags, 4); std::memcpy(&v[8], &fence, 8);
    std::memcpy(&v[16], &ctx, 4); v[20] = ring_idx; return v;
  }
  template <class T> static void add(std::vector<std::uint8_t>& v, T x) {
    const auto at = v.size(); v.resize(at + sizeof x); std::memcpy(&v[at], &x, sizeof x);
  }
  static std::uint32_t type(const std::vector<std::uint8_t>& r) { std::uint32_t t; std::memcpy(&t, r.data(), 4); return t; }
};
}  // namespace puente_prueba
