// reverseGPU conectada a la placa C06: el invitado la encuentra por los puertos PCI 0xCF8/0xCFC,
// junto a la C08, y le habla por MMIO del CPU como lo hará el driver virtio_gpu de Reverse Linux.
#include "android_boot_session.hpp"
#include "c06_motherboard.hpp"

#include <cstdio>
#include <filesystem>
#include <stdlib.h>

using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
namespace vgpu = reverse_windows::puente::vgpu;
constexpr std::size_t MiB = 1024 * 1024;
static int fallos = 0;
#define CHECK(c, what) do { if (!(c)) { ++fallos; std::printf("FALLA: %s\n", what); } } while (0)

int main() {
  auto name = (std::filesystem::temp_directory_path() / "puente-placa-XXXXXX").string();
  if (!::mkdtemp(name.data())) return 2;
  const std::filesystem::path dir(name);
  {
    PcMachine pc(256 * MiB);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, dir / "vram.rqvd");
    auto& cpu = pc.cpu;
    const auto cfg = [&](unsigned dev, unsigned off) {
      cpu.out_hook(0xcf8, 4, 0x80000000U | (dev << 11) | (off & ~3U));
      return cpu.in_hook(0xcfc, 4).value();
    };
    const auto cfg_w = [&](unsigned dev, unsigned off, std::uint32_t v) {
      cpu.out_hook(0xcf8, 4, 0x80000000U | (dev << 11) | (off & ~3U));
      cpu.out_hook(0xcfc, 4, v);
    };

    // 1. Enumeración del bus como lo hace Linux.
    unsigned found = 0, c08 = 0;
    for (unsigned dev = 0; dev < 32; ++dev) {
      const auto id = cfg(dev, 0);
      if (id == 0x10501AF4u) found = dev;
      if ((id & 0xffff) == 0x1B36 && (id >> 16) == 0xC083) c08 = dev;
    }
    CHECK(found == 4, "reverseGPU en la ranura 4");
    CHECK(c08 == 3, "la C08 sigue en la ranura 3");
    const std::uint64_t bar0 = (cfg(4, 0x10) & ~0xFu) | (std::uint64_t(cfg(4, 0x14)) << 32);
    const std::uint64_t bar2 = (cfg(4, 0x18) & ~0xFu) | (std::uint64_t(cfg(4, 0x1C)) << 32);
    CHECK(bar0 == PcMachine::kPciMmioBase + 0x01000000u && bar2 == PcMachine::kPciMmioBase + 0x01800000u,
          "BARs dentro de la ventana PCI de la placa (firmware)");
    CHECK(cfg(4, 4) & 2, "decodificación de memoria encendida");
    CHECK(cpu.mmio_claim_hook(bar0) && cpu.mmio_claim_hook(bar2) && !cpu.mmio_claim_hook(bar0 + 0x8000),
          "la placa enruta el MMIO de la tarjeta");

    // 2. Negociación virtio por MMIO del CPU.
    auto w8 = [&](unsigned o, std::uint8_t v) { cpu.mmio_write_hook(bar0 + o, v); };
    auto w16 = [&](unsigned o, std::uint16_t v) { w8(o, v & 0xff); w8(o + 1, v >> 8); };
    auto w32 = [&](std::uint64_t a, std::uint32_t v) { cpu.mmio_write32_hook(a, v); };
    auto r32 = [&](std::uint64_t a) { return cpu.mmio_read32_hook(a).value_or(0); };
    w8(20, 0); w8(20, 3);
    w32(bar0 + 0, 0); const auto f0 = r32(bar0 + 4);
    w32(bar0 + 0, 1); const auto f1 = r32(bar0 + 4);
    CHECK(f1 & 1, "VERSION_1");
    w32(bar0 + 8, 0); w32(bar0 + 12, f0); w32(bar0 + 8, 1); w32(bar0 + 12, f1);
    w8(20, 3 | 8);
    for (unsigned v = 0; v < 3; ++v) { w32(bar0 + 0x4000 + 16 * v, 0xFEE00000u); w32(bar0 + 0x4000 + 16 * v + 8, 0x41 + v); w32(bar0 + 0x4000 + 16 * v + 12, 0); }
    cfg_w(4, 0x9C, (cfg(4, 0x9C) & 0xffff) | (0x8002u << 16));
    const std::uint64_t ring = 64 * MiB;
    w16(22, 0); w16(24, 64); w16(26, 1);
    w32(bar0 + 32, std::uint32_t(ring)); w32(bar0 + 36, 0);
    w32(bar0 + 40, std::uint32_t(ring + 0x4000)); w32(bar0 + 44, 0);
    w32(bar0 + 48, std::uint32_t(ring + 0x8000)); w32(bar0 + 52, 0);
    w16(28, 1);
    w8(20, 3 | 4 | 8);

    // 3. GET_DISPLAY_INFO por la cola de control, en la RAM real del invitado.
    auto& ram = cpu.memory;
    std::uint8_t req[24] = {}; const std::uint32_t t = vgpu::GET_DISPLAY_INFO; std::memcpy(req, &t, 4);
    const std::uint64_t data = 80 * MiB, resp = data + 4096;
    ram.write_block(data, req, 24);
    auto put = [&](std::uint64_t a, auto v) { ram.write_block(a, reinterpret_cast<const std::uint8_t*>(&v), sizeof v); };
    put(ring, data); put(ring + 8, std::uint32_t(24)); put(ring + 12, std::uint16_t(1)); put(ring + 14, std::uint16_t(1));
    put(ring + 16, resp); put(ring + 24, std::uint32_t(408)); put(ring + 28, std::uint16_t(2)); put(ring + 30, std::uint16_t(0));
    put(ring + 0x4000 + 4, std::uint16_t(0)); put(ring + 0x4000 + 2, std::uint16_t(1));
    w32(bar0 + 0x3000, 0);
    std::uint8_t out[408] = {};
    ram.read_block(resp, out, sizeof out);
    std::uint32_t type, width, height; std::uint16_t used;
    std::memcpy(&type, out, 4); std::memcpy(&width, out + 32, 4); std::memcpy(&height, out + 36, 4);
    ram.read_block(ring + 0x8000 + 2, reinterpret_cast<std::uint8_t*>(&used), 2);
    CHECK(type == vgpu::OK_DISPLAY_INFO && width == 2340 && height == 1080, "pantalla 2340x1080 a través de la placa");
    CHECK(used == 1, "anillo used actualizado en la RAM del invitado");
    const auto* card = board.attached_reverse_gpu();
    CHECK(card && card->stats().interrupts == 1, "MSI-X entregada por la placa");
    std::printf("Placa C06: reverseGPU en ranura %u (BAR0 0x%llx, BAR2 0x%llx), C08 en ranura %u; "
                "comando respondido %ux%u; interrupciones %llu\n",
                found, (unsigned long long)bar0, (unsigned long long)bar2, c08, width, height,
                (unsigned long long)(card ? card->stats().interrupts : 0));
  }
  std::filesystem::remove_all(dir);
  std::printf("%s (%d fallas)\n", fallos ? "PLACA FALLA" : "PLACA OK", fallos);
  return fallos != 0;
}
