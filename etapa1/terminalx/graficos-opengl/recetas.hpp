// Las recetas ya preparadas se guardan: la gráfica traduce cada pareja de sombreadores una sola vez en la vida, no en
// cada arranque. El archivo es del controlador (sólo él sabe leerlo); aquí se cuida que nunca haga daño:
//   · lleva dueño (gráfica y versión de su controlador), largo y suma: si algo no cuadra, se tira y se empieza limpio;
//   · se escribe aparte y se cambia de golpe: un corte a media escritura deja el anterior entero;
//   · si el controlador se cae dos arranques seguidos con él puesto, queda vetado: con esa versión no se guarda ni se da más.
// Se guarda en un hilo aparte, en cuanto deja de nacer recetas un momento: Android puede cerrar la app sin avisar. Se incluye desde motor_gl.hpp.
#pragma once
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace mundox_gl::motor {
inline std::string recetas_en;                       // archivo; vacío = no se guarda
inline VkPipelineCache recetas = VK_NULL_HANDLE;
inline std::atomic<std::uint64_t> recetas_hechas{0}, recetas_ns{0}, recetas_leido{0}, recetas_escrito{0}, recetas_tiradas{0};
#ifndef MXGL_RECETAS_CALMA_MS
#define MXGL_RECETAS_CALMA_MS 1000                   // sin recetas nuevas este rato: se guarda (y si no para, cada cinco ratos)
#endif
inline constexpr std::size_t kRecetasTope = 64u << 20;

struct RecetasCabeza { char marca[8]; u32 fabricante, modelo, version, cero; std::uint8_t uuid[16]; std::uint64_t bytes, suma; };
inline std::uint64_t recetas_suma(const std::uint8_t* p, std::size_t n) { std::uint64_t h = 0xcbf29ce484222325ull ^ n; for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull; return h; }
inline RecetasCabeza recetas_cabeza() {
  VkPhysicalDeviceProperties pp{}; vkGetPhysicalDeviceProperties(phys, &pp); RecetasCabeza c{}; std::memcpy(c.marca, "MXRECET1", 8);
  c.fabricante = pp.vendorID; c.modelo = pp.deviceID; c.version = pp.driverVersion; std::memcpy(c.uuid, pp.pipelineCacheUUID, 16); return c;
}
inline std::vector<std::uint8_t> recetas_lee() {
  std::vector<std::uint8_t> d; std::FILE* f = std::fopen(recetas_en.c_str(), "rb"); if (!f) return d;
  RecetasCabeza c{}; const RecetasCabeza yo = recetas_cabeza(); bool ok = std::fread(&c, sizeof c, 1, f) == 1 && !std::memcmp(&c, &yo, offsetof(RecetasCabeza, bytes)) && c.bytes && c.bytes <= kRecetasTope;
  if (ok) { d.resize(std::size_t(c.bytes)); ok = std::fread(d.data(), 1, d.size(), f) == d.size() && std::fgetc(f) == EOF && recetas_suma(d.data(), d.size()) == c.suma; }
  std::fclose(f); if (!ok) { d.clear(); std::remove(recetas_en.c_str()); ++recetas_tiradas; } return d;
}
inline bool recetas_escribe(const std::vector<std::uint8_t>& d) {
  RecetasCabeza c = recetas_cabeza(); c.bytes = d.size(); c.suma = recetas_suma(d.data(), d.size()); const std::string t = recetas_en + ".nuevo";
  std::FILE* f = std::fopen(t.c_str(), "wb"); if (!f) return false;
  bool ok = std::fwrite(&c, sizeof c, 1, f) == 1 && std::fwrite(d.data(), 1, d.size(), f) == d.size() && !std::fflush(f) && !fsync(fileno(f)); ok = !std::fclose(f) && ok;
  if (ok) ok = !std::rename(t.c_str(), recetas_en.c_str()); if (!ok) std::remove(t.c_str()); return ok;
}
// Arranques que empezaron con el archivo puesto y no llegaron a la calma.
inline int recetas_intentos(int pon) {
  const std::string t = recetas_en + ".abriendo"; if (pon == 0) { std::remove(t.c_str()); return 0; }
  int n = 0; if (std::FILE* f = std::fopen(t.c_str(), "rb")) { n = std::fgetc(f); std::fclose(f); n = n < 0 ? 0 : n; }
  if (pon > 0) if (std::FILE* f = std::fopen(t.c_str(), "wb")) { std::fputc(std::min(n + 1, 9), f); std::fflush(f); fsync(fileno(f)); std::fclose(f); } return n;
}
// Un controlador que se cae con lo que él mismo escribió se volvería a caer con el siguiente: se deja apuntado cuál es.
inline bool recetas_vetado(bool pon) {
  const std::string t = recetas_en + ".vetada"; const RecetasCabeza yo = recetas_cabeza(); RecetasCabeza c{};
  if (pon) { if (std::FILE* f = std::fopen(t.c_str(), "wb")) { std::fwrite(&yo, sizeof yo, 1, f); std::fflush(f); fsync(fileno(f)); std::fclose(f); } return true; }
  std::FILE* f = std::fopen(t.c_str(), "rb"); if (!f) return false; const bool es = std::fread(&c, sizeof c, 1, f) == 1 && !std::memcmp(&c, &yo, sizeof c); std::fclose(f); if (!es) std::remove(t.c_str()); return es;   // otra versión: se le da otra oportunidad
}
class RecetasGuarda {
 public:
  explicit RecetasGuarda(std::size_t leido) : ultimo_(leido) { hilo_ = std::thread([this] { trabaja(); }); }
  ~RecetasGuarda() { { std::lock_guard<std::mutex> l(m_); fin_ = true; } c_.notify_all(); hilo_.join(); }
 private:
  void trabaja() {
    std::unique_lock<std::mutex> l(m_); std::uint64_t visto = ~0ull, guardado = ~0ull; int ratos = 0;
    while (!c_.wait_for(l, std::chrono::milliseconds(MXGL_RECETAS_CALMA_MS), [&] { return fin_; })) {
      const std::uint64_t ahora = recetas_hechas; const bool calma = ahora == visto; visto = ahora; if (ahora == guardado) { ratos = 0; continue; } if (!calma && ++ratos < 5) continue;
      guardado = ahora; ratos = 0; l.unlock(); guarda(); l.lock();
    }
  }
  void guarda() {
    try {
      std::size_t n = 0; if (vkGetPipelineCacheData(dev, recetas, &n, nullptr) == VK_SUCCESS && n && n <= kRecetasTope && (n > ultimo_ + 64 || n + 64 < ultimo_)) {   // unos bytes de relleno no son una receta nueva
        std::vector<std::uint8_t> d(n); if (vkGetPipelineCacheData(dev, recetas, &n, d.data()) == VK_SUCCESS && n) { d.resize(n); if (recetas_escribe(d)) { ultimo_ = n; recetas_escrito = n; } }   // si creció en medio, a la próxima calma
      }
      recetas_intentos(0);   // hasta aquí llegó entero: el archivo no hace daño
    } catch (const std::exception&) {}
  }
  std::mutex m_; std::condition_variable c_; bool fin_ = false; std::size_t ultimo_; std::thread hilo_;
};
inline void recetas_abre() {
  VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO}; std::vector<std::uint8_t> d;
  if (!recetas_en.empty()) {
    if (recetas_intentos(-1) >= 2) { recetas_vetado(true); std::remove(recetas_en.c_str()); recetas_intentos(0); ++recetas_tiradas; }
    if (recetas_vetado(false)) recetas_en.clear();
  }
  if (!recetas_en.empty()) {
    d = recetas_lee(); if (!d.empty()) recetas_intentos(1);
  }
  ci.initialDataSize = d.size(); ci.pInitialData = d.empty() ? nullptr : d.data();
  if (vkCreatePipelineCache(dev, &ci, nullptr, &recetas) != VK_SUCCESS) {
    recetas = VK_NULL_HANDLE; if (!d.empty()) { ++recetas_tiradas; d.clear(); std::remove(recetas_en.c_str()); recetas_intentos(0); }
    ci.initialDataSize = 0; ci.pInitialData = nullptr; if (vkCreatePipelineCache(dev, &ci, nullptr, &recetas) != VK_SUCCESS) { recetas = VK_NULL_HANDLE; return; }
  }
  recetas_leido = d.size(); if (!recetas_en.empty()) { static RecetasGuarda g(d.size()); }
}
inline VkPipeline prepara_receta(const VkGraphicsPipelineCreateInfo& pi) {
  const auto t0 = std::chrono::steady_clock::now(); VkPipeline p; VK(vkCreateGraphicsPipelines(dev, recetas, 1, &pi, nullptr, &p));
  recetas_ns += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); ++recetas_hechas; return p;
}
}  // namespace mundox_gl::motor
