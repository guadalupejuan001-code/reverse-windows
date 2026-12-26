// Banco de estrés: varios carriles dan a luz y escriben páginas a la vez; otros leen. Luego se comprueba todo.
#define MUNDO_X_PC_STATE_RAM 1
#include "memory_fabric.hpp"
#include <thread>
#include <vector>
#include <random>
#include <cstdio>
#include <cstring>
using namespace cosmic_pc;
int main(int argc, char** argv) {
  const std::uint64_t pages = 1 << 16, P = 4096;          // 256 MiB de memoria
  const unsigned threads = argc > 1 ? unsigned(atoi(argv[1])) : 8, rounds = argc > 2 ? unsigned(atoi(argv[2])) : 6;
  std::uint64_t bad = 0, births = 0;
  for (unsigned round = 0; round < rounds; ++round) {
    EtherStateRam ram(pages * P, pages * P);
    // algunas páginas ya existen antes (escritas bajo el bus)
    for (std::uint64_t i = 0; i < pages; i += 7) { std::uint64_t v = ~i; ram.write_block(i * P + 8, reinterpret_cast<const std::uint8_t*>(&v), 8); }
    std::atomic<std::uint64_t> wrong{0}, stop{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) pool.emplace_back([&, t] {
      tls_ram_lane = true;
      std::mt19937_64 rng(round * 1000 + t);
      for (unsigned n = 0; n < 60000; ++n) {
        // cada página tiene un dueño de escritura (como una página de un proceso); cualquiera puede leerla
        const std::uint64_t page = rng() % pages;
        if (page % threads == t) {
          const std::uint64_t a = page * P + 64;
          if (!ram.lane_writable(a, 8)) ram.lane_create_page(a);
          if (!ram.lane_writable(a, 8)) { wrong.fetch_add(1); continue; }
          std::uint64_t v = page * 0x9e3779b97f4a7c15ULL + 1;
          if (!ram.lane_write(a, reinterpret_cast<const std::uint8_t*>(&v), 8)) wrong.fetch_add(1);
          // el resto de la página recién nacida debe seguir en cero
          std::uint64_t z = 1;
          if (!ram.lane_read(page * P + 2048, reinterpret_cast<std::uint8_t*>(&z), 8) || z) wrong.fetch_add(1);
        } else {
          std::uint64_t v = 0;
          if (ram.lane_read(page * P + 64, reinterpret_cast<std::uint8_t*>(&v), 8) && v && v != page * 0x9e3779b97f4a7c15ULL + 1) wrong.fetch_add(1);
        }
      }
      tls_ram_lane = false;
    });
    for (auto& th : pool) th.join();
    // bajo el bus: todo lo escrito está, lo anterior sigue, lo no tocado es cero
    for (std::uint64_t i = 0; i < pages; ++i) {
      std::uint64_t v = 0, w = 0;
      ram.read_block(i * P + 64, reinterpret_cast<std::uint8_t*>(&v), 8);
      ram.read_block(i * P + 8, reinterpret_cast<std::uint8_t*>(&w), 8);
      if (v && v != i * 0x9e3779b97f4a7c15ULL + 1) ++bad;
      if (w != (i % 7 == 0 ? ~i : 0)) ++bad;
    }
    bad += wrong.load();
    // y después del estrés la memoria sigue aceptando trabajo normal del bus (llenar, borrar, reescribir)
    ram.fill(0, 0, 4096 * P);
    for (std::uint64_t i = 0; i < 4096; ++i) { std::uint64_t v = 1; ram.read_block(i * P + 64, reinterpret_cast<std::uint8_t*>(&v), 8); if (v) ++bad; }
  }
  births = qram_lane_births.load();
  std::printf("nacidas en carril %llu, fallos %llu\n", (unsigned long long)births, (unsigned long long)bad);
  return bad ? 1 : 0;
}
