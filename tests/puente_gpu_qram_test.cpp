// Paso 1 del puente: un juego pide 16 GiB de memoria GPU y el teléfono le da un presupuesto
// físico pequeño. Mide RAM real, derrame al respaldo y exactitud byte a byte.
#include "puente/gpu_qram_memory.hpp"

#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

using reverse_windows::puente::GpuQramMemory;

namespace {
constexpr std::uint64_t GiB = 1ull << 30, MiB = 1ull << 20;

// Respaldo en archivo: el lugar de QSSD en esta prueba.
class FileSpill final : public cosmic_pc::SparseRam::PageBacking {
 public:
  explicit FileSpill(const char* path) : fd_(::open(path, O_RDWR | O_CREAT | O_TRUNC, 0600)) {
    if (fd_ < 0) throw std::runtime_error("no se pudo abrir el respaldo");
    ::unlink(path);
  }
  ~FileSpill() override { ::close(fd_); }
  void read(std::uint64_t page, std::uint8_t* bytes) override {
    if (::pread(fd_, bytes, 4096, off_t(page) * 4096) != 4096) std::memset(bytes, 0, 4096);
  }
  void write(std::uint64_t page, const std::uint8_t* bytes) override {
    if (::pwrite(fd_, bytes, 4096, off_t(page) * 4096) != 4096) throw std::runtime_error("derrame");
  }
  void reset() noexcept override { if (::ftruncate(fd_, 0)) {} }
 private:
  int fd_;
};

struct Rng {
  std::uint64_t s;
  std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
};
void texture(std::vector<std::uint8_t>& out, std::uint64_t seed) {
  Rng r{seed * 0x9E3779B97F4A7C15ull + 1};
  for (std::size_t i = 0; i < out.size(); i += 8) { auto v = r.next(); std::memcpy(&out[i], &v, 8); }
}
double ms(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
void show(const char* stage, const GpuQramMemory& g) {
  const auto r = g.report();
  std::printf("%-34s reservado %6.2f GiB | RAM real %7.1f MiB | derramado %7.1f MiB | "
              "paginas-regla %8zu | paginas-datos %7zu\n",
              stage, double(r.allocated_bytes) / GiB, double(r.physical_bytes) / MiB,
              double(r.spilled_bytes) / MiB, r.rule_pages, r.dense_pages);
}
}  // namespace

int main() {
  const std::uint64_t logical = 16 * GiB, budget = 512 * MiB, texture_bytes = 1 * GiB;
  GpuQramMemory gpu(logical, budget, std::make_unique<FileSpill>("/tmp/puente-qssd.bin"));
  const auto start = std::chrono::steady_clock::now();

  // 1. Render targets, depth y buffers recién creados: el juego los reserva en cero.
  std::vector<std::uint64_t> targets;
  for (int i = 0; i < 48; ++i) targets.push_back(gpu.allocate(128 * MiB));  // 6 GiB
  show("1. 6 GiB de buffers en cero", gpu);

  // 2. Clears de color (negro opaco) y de profundidad (1.0f): 4 GiB por regla.
  for (int i = 0; i < 16; ++i) gpu.fill(targets[i], 0xFF000000FF000000ull, 128 * MiB);
  for (int i = 16; i < 32; ++i) gpu.fill(targets[i], 0x3F8000003F800000ull, 128 * MiB);
  show("2. 4 GiB de esos limpiados (regla)", gpu);

  // 3. Texturas con datos reales (incompresibles), el doble del presupuesto.
  std::vector<std::uint8_t> chunk(16 * MiB);
  std::vector<std::uint64_t> textures;
  for (std::uint64_t done = 0; done < texture_bytes; done += chunk.size()) {
    const auto address = gpu.allocate(chunk.size());
    texture(chunk, textures.size());
    gpu.write(address, chunk.data(), chunk.size());
    textures.push_back(address);
  }
  show("3. + 1 GiB de texturas reales", gpu);
  const double write_ms = ms(start);

  // 4. Exactitud: cada textura se relee completa y se compara.
  std::vector<std::uint8_t> back(chunk.size());
  std::size_t errors = 0;
  const auto verify = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < textures.size(); ++i) {
    texture(chunk, i);
    gpu.read(textures[i], back.data(), back.size());
    errors += std::memcmp(chunk.data(), back.data(), chunk.size()) != 0;
  }
  std::uint64_t probe = 0;
  gpu.read(targets[3] + 12345 * 8, &probe, 8);
  errors += probe != 0xFF000000FF000000ull;
  gpu.read(targets[20] + 999 * 8, &probe, 8);
  errors += probe != 0x3F8000003F800000ull;
  gpu.read(targets[40] + 4096 * 7, &probe, 8);
  errors += probe != 0;
  const double verify_ms = ms(verify);

  // 5. El Adreno pide una textura de 16 MiB: solo eso se materializa.
  const auto* bytes = gpu.materialize(textures.back(), chunk.size());
  texture(chunk, textures.size() - 1);
  errors += std::memcmp(bytes, chunk.data(), chunk.size()) != 0;

  const auto r = gpu.report();
  const double reserved = double(r.allocated_bytes), real = double(r.physical_bytes);
  std::printf("\nRESULTADO: juego ve %.0f GiB, reservó %.2f GiB; RAM real %.1f MiB (presupuesto %.0f MiB)\n",
              double(logical) / GiB, reserved / GiB, real / MiB, double(budget) / MiB);
  std::printf("Ratio reservado/RAM real: %.1fx | derramado a QSSD: %.1f MiB | materializado: %.1f MiB\n",
              reserved / real, double(r.spilled_bytes) / MiB, double(r.materialized_bytes) / MiB);
  std::printf("Tiempo: escribir %.0f ms, verificar 1 GiB %.0f ms | errores: %zu\n", write_ms, verify_ms, errors);
  std::printf(errors ? "PUENTE_QRAM FALLA\n" : "PUENTE_QRAM OK\n");
  return errors ? 1 : 0;
}
