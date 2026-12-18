// Memoria unificada: CPU y GPU comparten los 64 GiB lógicos de QRAM.
// El juego carga una textura en RAM y la sube a la GPU. Separado = copia; unificado = misma página.
#include "puente/gpu_qram_memory.hpp"
#include <chrono>
#include <cstdio>

using reverse_windows::puente::GpuQramMemory;
using Ram = cosmic_pc::SparseRam;
constexpr std::uint64_t GiB = 1ull << 30, MiB = 1ull << 20;

static void texture(std::vector<std::uint8_t>& out, std::uint64_t seed) {
  std::uint64_t s = seed * 0x9E3779B97F4A7C15ull + 1;
  for (std::size_t i = 0; i < out.size(); i += 8) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; std::memcpy(&out[i], &s, 8); }
}
static double ms(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

int main() {
  const std::uint64_t logical = 64 * GiB, budget = 2 * GiB, load = 512 * MiB;
  std::vector<std::uint8_t> chunk(16 * MiB), back(16 * MiB);
  std::size_t errors = 0;

  // A. Separado: RAM de la CPU y memoria de la GPU son dos QRAM distintas.
  double separate_ms;
  std::uint64_t separate_physical, separate_copied = 0;
  {
    Ram cpu(logical, budget);
    GpuQramMemory gpu(16 * GiB, budget);
    for (std::uint64_t off = 0; off < load; off += chunk.size()) {
      texture(chunk, off); cpu.write_block(4 * GiB + off, chunk.data(), chunk.size());
    }
    const auto t = std::chrono::steady_clock::now();
    const auto dst = gpu.allocate(load);
    for (std::uint64_t off = 0; off < load; off += chunk.size()) {  // la subida clásica: leer y copiar
      cpu.read_block(4 * GiB + off, chunk.data(), chunk.size());
      gpu.write(dst + off, chunk.data(), chunk.size());
      separate_copied += chunk.size();
    }
    separate_ms = ms(t);
    separate_physical = cpu.metrics().allocated_bytes + gpu.report().physical_bytes;
  }

  // B. Unificado: una sola QRAM; la GPU tiene su ventana en los últimos 16 GiB.
  auto qram = std::make_shared<Ram>(logical, budget);
  GpuQramMemory gpu(qram, 48 * GiB, 16 * GiB);
  for (std::uint64_t off = 0; off < load; off += chunk.size()) {
    texture(chunk, off); qram->write_block(4 * GiB + off, chunk.data(), chunk.size());
  }
  const auto t = std::chrono::steady_clock::now();
  const auto resource = gpu.import(4 * GiB, load);  // la subida unificada: ninguna copia
  const double unified_ms = ms(t);
  for (std::uint64_t off = 0; off < load; off += chunk.size()) {
    texture(chunk, off);
    gpu.read(resource + off, back.data(), back.size());
    errors += std::memcmp(chunk.data(), back.data(), chunk.size()) != 0;
  }
  const auto rt = gpu.allocate(256 * MiB);  // render target propio de la GPU, en cero
  gpu.fill(rt, 0xFF000000FF000000ull, 256 * MiB);
  std::uint64_t probe = 0; qram->read_block(rt + 4096, reinterpret_cast<std::uint8_t*>(&probe), 8);
  errors += probe != 0xFF000000FF000000ull;  // la CPU ve lo que pintó la GPU
  const auto r = gpu.report();

  std::printf("Textura de %llu MiB cargada por el juego y subida a la GPU\n", (unsigned long long)(load / MiB));
  std::printf("SEPARADO : copiado %6.1f MiB | RAM real %6.1f MiB | subida %7.1f ms\n",
              double(separate_copied) / MiB, double(separate_physical) / MiB, separate_ms);
  std::printf("UNIFICADO: copiado %6.1f MiB | RAM real %6.1f MiB | subida %7.3f ms | compartido %.0f MiB\n",
              0.0, double(r.physical_bytes) / MiB, unified_ms, double(r.imported_bytes) / MiB);
  std::printf("CPU ve el render target de la GPU: %s | errores: %zu\n%s\n",
              probe == 0xFF000000FF000000ull ? "si" : "no", errors, errors ? "UNIFICADA FALLA" : "UNIFICADA OK");
  return errors != 0;
}
