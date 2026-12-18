// reverseGPU: esta prueba hace exactamente lo que hace el driver virtio_gpu de Linux
// (PCI, capacidades, colas, MSI-X, comandos 2D y 3D) contra la tarjeta, sobre QRAM de 64 GiB.
#include "puente/reverse_gpu.hpp"
#include "sparse_ram.hpp"

#include <cstdio>

using namespace reverse_windows::puente;
using Ram = cosmic_pc::SparseRam;
constexpr std::uint64_t GiB = 1ull << 30, MiB = 1ull << 20;

// Motor de prueba: hace el papel de Venus/Adreno y registra todo lo que recibe.
struct MotorPrueba : Motor3D {
  std::map<std::uint32_t, std::vector<std::uint8_t>> blobs;
  std::uint64_t submitted = 0, fences = 0;
  std::array<std::uint64_t, 4> per_ring{};
  std::vector<Capset> capsets() override { return {{vgpu::CAPSET_VENUS, 1, 160}}; }
  std::vector<std::uint8_t> capset(std::uint32_t, std::uint32_t) override { return std::vector<std::uint8_t>(160, 0x5A); }
  bool create_context(std::uint32_t, std::uint32_t capset, const std::string&) override { return capset == vgpu::CAPSET_VENUS; }
  void destroy_context(std::uint32_t) override {}
  bool submit(std::uint32_t, const std::uint8_t*, std::size_t bytes) override { submitted += bytes; return true; }
  bool create_blob(std::uint32_t, std::uint32_t id, std::uint32_t, std::uint32_t, std::uint64_t, std::uint64_t size,
                   const std::vector<std::pair<std::uint64_t, std::uint32_t>>&, std::uint8_t** host) override {
    *host = (blobs[id] = std::vector<std::uint8_t>(size)).data(); return true;
  }
  void destroy_resource(std::uint32_t id) override { blobs.erase(id); }
  void fence(std::uint32_t, unsigned ring, std::uint64_t, std::function<void()> done) override {
    ++fences; if (ring < per_ring.size()) ++per_ring[ring]; done();
  }
};

static int fallos = 0;
#define CHECK(cond, what) do { if (!(cond)) { ++fallos; std::printf("FALLA: %s\n", what); } } while (0)

int main() {
  Ram ram(64 * GiB, 1 * GiB);  // RAM del invitado = QRAM unificada
  auto motor = std::make_shared<MotorPrueba>();
  unsigned msis = 0;
  ReverseGpu<Ram> gpu(ram, [&](std::uint32_t a, std::uint16_t) { msis += a == 0xFEE00000u; return true; }, motor);
  std::uint64_t presented = 0;
  std::uint32_t last_w = 0, last_h = 0;
  gpu.set_presenter([&](const std::uint8_t*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t w, std::uint32_t h) {
    presented += std::uint64_t(w) * h; last_w = w; last_h = h;
  });

  // 1. PCI: identidad, tamaño de BARs, asignación.
  CHECK((gpu.config_word(0) & 0xffff) == 0x1AF4 && (gpu.config_word(0) >> 16) == 0x1050, "identidad virtio-gpu");
  CHECK((gpu.config_word(0x2C) & 0xffff) == 0x1B36, "subsistema reverseGPU");
  gpu.config_write(0x10, 4, 0xffffffffu); gpu.config_write(0x14, 4, 0xffffffffu);
  CHECK((~(gpu.config_word(0x10) & ~0xFu) + 1) == 0x8000, "tamaño BAR0");
  gpu.config_write(0x10, 4, 0xF0000000u); gpu.config_write(0x14, 4, 0);
  gpu.config_write(0x18, 4, 0); gpu.config_write(0x1C, 4, 0x4);  // BAR2 en 16 GiB físicos
  gpu.config_write(0x04, 2, 0x6);                                // memoria + bus master
  const std::uint64_t bar0 = gpu.bar0(), bar2 = gpu.bar2();
  CHECK(bar0 == 0xF0000000u && bar2 == 0x400000000ull, "BARs asignados");

  // 2. Capacidades virtio (como virtio_pci_modern_probe).
  unsigned types = 0;
  for (unsigned p = gpu.config_word(0x34) & 0xff; p; p = (gpu.config_word(p) >> 8) & 0xff)
    if ((gpu.config_word(p) & 0xff) == 0x09) types |= 1u << ((gpu.config_word(p) >> 24) & 0xff);
  CHECK(types == ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 8)), "capacidades común/notify/isr/device/shm");

  // 3. Negociación virtio.
  auto c8 = [&](unsigned o, std::uint8_t v) { gpu.write(bar0 + o, v); };
  auto c16 = [&](unsigned o, std::uint16_t v) { c8(o, v & 0xff); c8(o + 1, v >> 8); };
  auto c32 = [&](unsigned o, std::uint32_t v) { gpu.write32(bar0 + o, v); };
  auto c64 = [&](unsigned o, std::uint64_t v) { c32(o, std::uint32_t(v)); c32(o + 4, std::uint32_t(v >> 32)); };
  c8(20, 0); c8(20, 1 | 2);
  c32(0, 0); const std::uint32_t f0 = gpu.read32(bar0 + 4);
  c32(0, 1); const std::uint32_t f1 = gpu.read32(bar0 + 4);
  CHECK((f0 & 0x1D) == 0x19 && (f1 & 1), "features VIRGL+BLOB+CONTEXT_INIT+VERSION_1");
  c32(8, 0); c32(12, f0); c32(8, 1); c32(12, f1);
  c8(20, 1 | 2 | 8);
  CHECK(gpu.read(bar0 + 20) & 8, "FEATURES_OK");
  // MSI-X: vector 0 config, 1 control, 2 cursor.
  for (unsigned v = 0; v < 3; ++v) { c32(0x4000 + 16 * v, 0xFEE00000u); c32(0x4000 + 16 * v + 8, 0x40 + v); c32(0x4000 + 16 * v + 12, 0); }
  gpu.config_write(0x9C + 2, 2, 0x8000 | 2);
  const std::uint64_t ring = 2 * GiB;
  for (unsigned q = 0; q < 2; ++q) {
    c16(22, q); c16(24, 64); c16(26, q + 1);
    c64(32, ring + q * 0x10000); c64(40, ring + q * 0x10000 + 0x4000); c64(48, ring + q * 0x10000 + 0x8000);
    c16(28, 1);
  }
  c8(20, 1 | 2 | 4 | 8);

  // Envío de un comando: descriptores legible + escribible, anillo avail, notify.
  std::uint16_t avail = 0;
  auto send = [&](unsigned q, const std::vector<std::uint8_t>& req, std::size_t reply_bytes) {
    const std::uint64_t base = ring + q * 0x10000, data = 3 * GiB, resp = data + 0x100000;
    ram.write_block(data, req.data(), req.size());
    auto d = [&](unsigned i, std::uint64_t a, std::uint32_t l, std::uint16_t f, std::uint16_t n) {
      ram.write_block(base + 16 * i, reinterpret_cast<const std::uint8_t*>(&a), 8);
      ram.write_block(base + 16 * i + 8, reinterpret_cast<const std::uint8_t*>(&l), 4);
      ram.write_block(base + 16 * i + 12, reinterpret_cast<const std::uint8_t*>(&f), 2);
      ram.write_block(base + 16 * i + 14, reinterpret_cast<const std::uint8_t*>(&n), 2);
    };
    d(0, data, std::uint32_t(req.size()), 1, 1);
    d(1, resp, std::uint32_t(reply_bytes), 2, 0);
    const std::uint16_t head = 0;
    ram.write_block(base + 0x4000 + 4 + 2 * (avail % 64), reinterpret_cast<const std::uint8_t*>(&head), 2);
    ++avail;
    ram.write_block(base + 0x4000 + 2, reinterpret_cast<const std::uint8_t*>(&avail), 2);
    gpu.write32(bar0 + 0x3000 + 4 * q, q);
    std::vector<std::uint8_t> out(reply_bytes);
    ram.read_block(resp, out.data(), out.size());
    return out;
  };
  auto cmd = [](std::uint32_t type, std::uint32_t ctx = 0, std::uint32_t flags = 0, std::uint64_t fence = 0, std::uint8_t ring = 0) {
    std::vector<std::uint8_t> v(24, 0);
    std::memcpy(&v[0], &type, 4); std::memcpy(&v[4], &flags, 4); std::memcpy(&v[8], &fence, 8);
    std::memcpy(&v[16], &ctx, 4); v[20] = ring; return v;
  };
  auto add = [](std::vector<std::uint8_t>& v, auto x) { const auto at = v.size(); v.resize(at + sizeof x); std::memcpy(&v[at], &x, sizeof x); };
  auto type = [](const std::vector<std::uint8_t>& r) { std::uint32_t t; std::memcpy(&t, r.data(), 4); return t; };
  auto u32 = [](const std::vector<std::uint8_t>& r, std::size_t at) { std::uint32_t t; std::memcpy(&t, r.data() + at, 4); return t; };

  // 4. Pantalla 2D: escritorio a 2340×1080.
  auto r = send(0, cmd(vgpu::GET_DISPLAY_INFO), 24 + 384);
  CHECK(type(r) == vgpu::OK_DISPLAY_INFO && u32(r, 32) == 2340 && u32(r, 36) == 1080, "pantalla 2340x1080");
  const std::uint32_t W = 2340, H = 1080;
  auto c = cmd(vgpu::RESOURCE_CREATE_2D); add(c, 1u); add(c, 1u); add(c, W); add(c, H);
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA, "crear framebuffer");
  const std::uint64_t fb = 1 * GiB;
  c = cmd(vgpu::RESOURCE_ATTACH_BACKING); add(c, 1u); add(c, 1u); add(c, fb); add(c, W * H * 4); add(c, 0u);
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA, "respaldo en QRAM");
  std::vector<std::uint8_t> pixels(std::size_t(W) * H * 4, 0x80);
  ram.write_block(fb, pixels.data(), pixels.size());
  auto transfer_flush = [&](std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    auto t = cmd(vgpu::TRANSFER_TO_HOST_2D); add(t, x); add(t, y); add(t, w); add(t, h);
    add(t, std::uint64_t(y) * W * 4 + std::uint64_t(x) * 4); add(t, 1u); add(t, 0u);
    auto f = cmd(vgpu::RESOURCE_FLUSH); add(f, x); add(f, y); add(f, w); add(f, h); add(f, 1u); add(f, 0u);
    return type(send(0, t, 24)) == vgpu::OK_NODATA && type(send(0, f, 24)) == vgpu::OK_NODATA;
  };
  c = cmd(vgpu::SET_SCANOUT); add(c, 0u); add(c, 0u); add(c, W); add(c, H); add(c, 0u); add(c, 1u);
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA, "scanout");
  CHECK(transfer_flush(0, 0, W, H) && presented == std::uint64_t(W) * H, "primer cuadro completo");
  // El cursor cambia 64×64: solo eso viaja.
  CHECK(transfer_flush(1200, 500, 64, 64) && last_w == 64 && last_h == 64, "solo el rectángulo cambiado");

  // 5. 3D con Venus: capset, contexto con context_init, blob host-visible, submit, carriles.
  c = cmd(vgpu::GET_CAPSET_INFO); add(c, 0u); add(c, 0u);
  r = send(0, c, 40);
  CHECK(type(r) == vgpu::OK_CAPSET_INFO && u32(r, 24) == vgpu::CAPSET_VENUS, "capset Venus");
  c = cmd(vgpu::CTX_CREATE, 7); add(c, 5u); add(c, std::uint32_t(vgpu::CAPSET_VENUS)); for (char ch : std::string("juego")) c.push_back(ch);
  c.resize(24 + 8 + 64, 0);
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA, "contexto Venus");
  c = cmd(vgpu::RESOURCE_CREATE_BLOB, 7); add(c, 9u); add(c, std::uint32_t(vgpu::BLOB_MEM_HOST3D)); add(c, 1u); add(c, 0u);
  add(c, std::uint64_t(1)); add(c, std::uint64_t(MiB));
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA, "blob host-visible");
  c = cmd(vgpu::RESOURCE_MAP_BLOB, 7); add(c, 9u); add(c, 0u); add(c, std::uint64_t(0));
  CHECK(type(send(0, c, 32)) == vgpu::OK_MAP_INFO, "mapear blob en la ventana");
  gpu.write32(bar2 + 4096, 0xCAFEF00Du);
  std::uint32_t seen; std::memcpy(&seen, motor->blobs[9].data() + 4096, 4);
  CHECK(seen == 0xCAFEF00Du && gpu.read32(bar2 + 4096) == 0xCAFEF00Du, "el invitado escribe directo en la memoria del motor");
  c = cmd(vgpu::RESOURCE_CREATE_BLOB, 7); add(c, 10u); add(c, std::uint32_t(vgpu::BLOB_MEM_GUEST)); add(c, 0u); add(c, 1u);
  add(c, std::uint64_t(0)); add(c, std::uint64_t(64 * MiB)); add(c, std::uint64_t(5 * GiB)); add(c, std::uint32_t(64 * MiB)); add(c, 0u);
  CHECK(type(send(0, c, 24)) == vgpu::OK_NODATA && !motor->blobs.count(10), "blob de invitado = páginas QRAM, cero copias");
  for (std::uint8_t lane = 0; lane < 3; ++lane)
    for (int k = 0; k < 4; ++k) {
      c = cmd(vgpu::SUBMIT_3D, 7, vgpu::FLAG_FENCE | vgpu::FLAG_INFO_RING_IDX, 100 + lane * 10 + k, lane);
      add(c, 256u); add(c, 0u); c.resize(c.size() + 256, 0x11);
      r = send(0, c, 24);
      CHECK(type(r) == vgpu::OK_NODATA && r[20] == lane, "submit con fence en su carril");
    }
  CHECK(motor->submitted == 12 * 256 && motor->per_ring[0] == 4 && motor->per_ring[1] == 4 && motor->per_ring[2] == 4, "tres carriles");
  CHECK(msis == gpu.stats().interrupts && msis > 0, "interrupciones MSI-X");

  const auto& s = gpu.stats();
  std::printf("reverseGPU: %llu comandos, %llu interrupciones MSI-X, %llu submits (%llu bytes), fences por carril %llu/%llu/%llu\n",
              (unsigned long long)s.commands, (unsigned long long)s.interrupts, (unsigned long long)s.submits,
              (unsigned long long)s.submit_bytes, (unsigned long long)s.ring_fences[0],
              (unsigned long long)s.ring_fences[1], (unsigned long long)s.ring_fences[2]);
  std::printf("Pantalla: %llu píxeles entregados, %llu no tocados (el cursor solo movió %ux%u)\n",
              (unsigned long long)s.flushed_pixels, (unsigned long long)s.skipped_pixels, last_w, last_h);
  std::printf("%s (%d fallas)\n", fallos ? "REVERSE_GPU FALLA" : "REVERSE_GPU OK", fallos);
  return fallos != 0;
}
