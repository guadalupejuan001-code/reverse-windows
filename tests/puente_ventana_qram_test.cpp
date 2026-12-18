// La ventana de memoria de reverseGPU ya es QRAM de la máquina: el invitado escribe a velocidad de RAM
// en un blob mapeado, la GPU lo recibe; la GPU escribe su resultado y el invitado lo ve.
// Solo viajan las páginas que cambiaron. Además: E820 y ACPI de la placa con la ventana de 64 bits.
#include "android_boot_session.hpp"
#include "c06_motherboard.hpp"
#include "puente_driver.hpp"
#include "sparse_ram.hpp"

#include <cstdio>
#include <filesystem>
#include <map>
#include <stdlib.h>

using namespace reverse_windows::puente;
using puente_prueba::Conductor;
using Ram = cosmic_pc::SparseRam;
constexpr std::uint64_t GiB = 1ull << 30, MiB = 1ull << 20;
static int fallos = 0;
#define CHECK(c, what) do { if (!(c)) { ++fallos; std::printf("FALLA: %s\n", what); } } while (0)

struct Motor : Motor3D {
  std::map<std::uint32_t, std::vector<std::uint8_t>> blobs;
  std::vector<Capset> capsets() override { return {{vgpu::CAPSET_VENUS, 1, 160}}; }
  std::vector<std::uint8_t> capset(std::uint32_t, std::uint32_t) override { return std::vector<std::uint8_t>(160); }
  bool create_context(std::uint32_t, std::uint32_t, const std::string&) override { return true; }
  void destroy_context(std::uint32_t) override {}
  bool submit(std::uint32_t, const std::uint8_t*, std::size_t) override {
    // "La GPU" lee el buffer de vértices del blob 1 y escribe un resultado en la página 100 del blob 2.
    auto& in = blobs[1]; auto& out = blobs[2];
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 4096; ++i) sum += in[i];
    std::memcpy(out.data() + 100 * 4096, &sum, 8);
    return true;
  }
  bool create_blob(std::uint32_t, std::uint32_t id, std::uint32_t, std::uint32_t, std::uint64_t, std::uint64_t size,
                   const std::vector<std::pair<std::uint64_t, std::uint32_t>>&, std::uint8_t** host) override {
    *host = (blobs[id] = std::vector<std::uint8_t>(size)).data(); return true;
  }
  void destroy_resource(std::uint32_t) override {}
  void fence(std::uint32_t, unsigned, std::uint64_t, std::function<void()> done) override { done(); }
};

int main() {
  // A. Tarjeta con la ventana en QRAM: 8 GiB alineados al final de 64 GiB lógicos.
  {
    using Fabric = cosmic_pc::MemoryFabric;
    Fabric ram(64 * GiB);  // la RAM de la máquina: QRAM con vigilantes
    auto motor = std::make_shared<Motor>();
    ReverseGpu<Fabric> gpu(ram, [](std::uint32_t, std::uint16_t) { return true; }, motor);
    gpu.place_bars(0xE1000000u, 0);
    gpu.use_machine_memory(56 * GiB, 8 * GiB);
    const auto watch = ram.add_device_watch(56 * GiB, 8 * GiB);
    gpu.set_write_watch([&](std::vector<std::uint32_t>& p) {
      const auto& w = ram.device_watch(watch); if (w.full()) return false; p = w.pages(); return true;
    }, [&] { ram.acknowledge_device_watch(watch); });
    CHECK(gpu.bar2() == 56 * GiB && gpu.hostmem_bytes() == 8 * GiB, "ventana de 8 GiB en QRAM");
    CHECK(!gpu.claims(gpu.bar2() + 4096), "la ventana no es MMIO: la CPU entra por RAM");
    Conductor<ReverseGpu<Fabric>, Fabric> d{gpu, ram, 2 * GiB, 3 * GiB};
    d.bring_up(gpu.bar0());
    auto c = d.cmd(vgpu::CTX_CREATE, 7); d.add(c, 0u); d.add(c, std::uint32_t(vgpu::CAPSET_VENUS)); c.resize(24 + 8 + 64);
    CHECK(d.type(d.send(c, 24)) == vgpu::OK_NODATA, "contexto");
    for (std::uint32_t id : {1u, 2u}) {
      c = d.cmd(vgpu::RESOURCE_CREATE_BLOB, 7); d.add(c, id); d.add(c, std::uint32_t(vgpu::BLOB_MEM_HOST3D)); d.add(c, 1u); d.add(c, 0u);
      d.add(c, std::uint64_t(id)); d.add(c, std::uint64_t(64 * MiB));
      CHECK(d.type(d.send(c, 24)) == vgpu::OK_NODATA, "blob 64 MiB");
      c = d.cmd(vgpu::RESOURCE_MAP_BLOB, 7); d.add(c, id); d.add(c, 0u); d.add(c, std::uint64_t((id - 1) * 64 * MiB));
      CHECK(d.type(d.send(c, 32)) == vgpu::OK_MAP_INFO, "mapear en la ventana QRAM");
    }
    // El invitado llena una página de vértices con escrituras normales a RAM.
    std::vector<std::uint8_t> verts(4096);
    std::uint64_t expected = 0;
    for (std::size_t i = 0; i < verts.size(); ++i) { verts[i] = std::uint8_t(i * 7); expected += verts[i]; }
    ram.write_block(gpu.bar2(), verts.data(), verts.size());
    c = d.cmd(vgpu::SUBMIT_3D, 7, vgpu::FLAG_FENCE, 1); d.add(c, 16u); d.add(c, 0u); c.resize(c.size() + 16);
    CHECK(d.type(d.send(c, 24)) == vgpu::OK_NODATA, "submit");
    std::uint64_t got = 0;
    ram.read_block(gpu.bar2() + 64 * MiB + 100 * 4096, reinterpret_cast<std::uint8_t*>(&got), 8);
    CHECK(got == expected, "el invitado lee el resultado que escribió la GPU");
    const auto& s = gpu.stats();
    CHECK(s.synced_to_gpu == 4096 && s.synced_to_guest == 4096, "solo viajaron las 2 páginas que cambiaron");
    CHECK(s.sync_pages_checked <= 2, "el vigilante señala la página: no se revisa la ventana");
    std::printf("Ventana QRAM 8 GiB: blobs 2x64 MiB mapeados; páginas revisadas %llu, hacia GPU %llu B, hacia invitado %llu B "
                "(de %llu MiB mapeados); resultado GPU %llu == %llu\n",
                (unsigned long long)s.sync_pages_checked, (unsigned long long)s.synced_to_gpu,
                (unsigned long long)s.synced_to_guest, (unsigned long long)(128), (unsigned long long)got,
                (unsigned long long)expected);
  }

  // B. Placa C06 con 16 GiB lógicos: reserva E820 + ventana ACPI de 64 bits.
  {
    auto name = (std::filesystem::temp_directory_path() / "puente-ventana-XXXXXX").string();
    if (!::mkdtemp(name.data())) return 2;
    const std::filesystem::path dir(name);
    {
      cosmic_pc::PcMachine pc(16 * GiB);
      pc.boot_demo();
      reverse_windows::PcMotherboardC06 board(pc, nullptr, {}, 0, dir / "vram.rqvd");
      auto* card = board.attached_reverse_gpu();
      const auto [base, bytes] = pc.device_memory();
      CHECK(card && card->machine_memory() && card->bar2() == base && bytes == 2 * GiB,
            "la placa reserva 2 GiB de QRAM para la tarjeta");
      CHECK(!pc.cpu.mmio_claim_hook(base + 12345), "la CPU accede a la ventana como RAM");
      // El DSDT que de verdad quedó instalado en la RAM del invitado (no uno armado aparte).
      const auto dsdt = reverse_windows::AcpiC06::dsdt_address;
      std::vector<std::uint8_t> aml(pc.cpu.read32(dsdt + 4));
      pc.cpu.memory.read_block(dsdt, aml.data(), aml.size());
      bool qword = false;
      for (std::size_t i = 0; i + 46 <= aml.size(); ++i)
        if (aml[i] == 0x8A && aml[i + 1] == 0x2B) {
          std::uint64_t lo, len; std::memcpy(&lo, &aml[i + 14], 8); std::memcpy(&len, &aml[i + 38], 8);
          qword = lo == base && len == bytes;
        }
      CHECK(qword, "ACPI publica la ventana de 64 bits");
      std::printf("Placa 16 GiB: ventana QRAM de la tarjeta en 0x%llx (%llu MiB), E820 reservado, ACPI QWordMemory\n",
                  (unsigned long long)base, (unsigned long long)(bytes / MiB));
    }
    std::filesystem::remove_all(dir);
  }
  std::printf("%s (%d fallas)\n", fallos ? "VENTANA_QRAM FALLA" : "VENTANA_QRAM OK", fallos);
  return fallos != 0;
}
