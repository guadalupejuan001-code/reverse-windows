// Banco de pruebas del motor OpenGL Mundo X: programas OpenGL reales de este servidor le hablan al motor
// por un zócalo (el mismo idioma virgl que usa Reverse D Linux), sin pasar por la máquina emulada.
//   ./puente_prueba [zocalo]      y en otra terminal:  LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=virpipe glxgears
#include "motor_gl.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <csignal>
using namespace mundox_gl::motor;
static bool rd(int fd, void* b, size_t n) { auto* p = static_cast<std::uint8_t*>(b); while (n) { ssize_t r = read(fd, p, n); if (r <= 0) return false; p += r; n -= size_t(r); } return true; }
static bool wr(int fd, const void* b, size_t n) { auto* p = static_cast<const std::uint8_t*>(b); while (n) { ssize_t r = write(fd, p, n); if (r <= 0) return false; p += r; n -= size_t(r); } return true; }
int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "/tmp/.virgl_test"; signal(SIGPIPE, SIG_IGN);
  spv_dir = "-"; if (!start()) { std::fprintf(stderr, "sin motor: %s\n", broken_why.c_str()); return 2; }
  std::vector<std::uint8_t> caps; for (const auto& run : mundox_gl::kCapsRuns) caps.insert(caps.end(), run[0], std::uint8_t(run[1]));
  int ls = socket(AF_UNIX, SOCK_STREAM, 0); sockaddr_un a{}; a.sun_family = AF_UNIX; std::strncpy(a.sun_path, path, sizeof a.sun_path - 1); unlink(path);
  if (bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(ls, 4)) { perror("zocalo"); return 1; }
  std::fprintf(stderr, "motor listo en %s\n", path);
  for (u32 ctx = 1;; ++ctx) {
    int fd = accept(ls, nullptr, nullptr); if (fd < 0) break;
    std::set<u32> mine; const auto d0 = draws; const auto t0 = std::chrono::steady_clock::now(); std::uint64_t gets = 0, puts = 0, subs = 0, unknown_orders = 0;
    for (;;) {
      u32 h[2]; if (!rd(fd, h, 8)) break;
      const u32 len = h[0], cmd = h[1];
      if (cmd == 8) { std::vector<char> name(len); if (len && !rd(fd, name.data(), len)) break; }                       // CREATE_RENDERER (largo en bytes)
      else if (cmd == 10) { }                                                                                           // PING: sin respuesta = protocolo básico
      else if (cmd == 1 || cmd == 9) { const u32 n = cmd == 1 ? mundox_gl::kCapsV1 : mundox_gl::kCapsV2; u32 r[2] = {n + 1, cmd == 1 ? 1u : 2u}; if (!wr(fd, r, 8) || !wr(fd, caps.data(), n)) break; }
      else if (cmd == 2) { u32 r[10]; if (!rd(fd, r, 40)) break; next_levels = r[8] + 1; if (std::getenv("PUENTE_TRAZA")) std::fprintf(stderr, "crea %u destino %u formato %u bind %x %ux%u prof %u capas %u niveles %u\n", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8] + 1); resource_create(r[0], r[1], r[2], r[3], r[4], r[5]); mine.insert(r[0]); }
      else if (cmd == 3) { u32 id; if (!rd(fd, &id, 4)) break; if (std::getenv("PUENTE_TRAZA")) { auto it = res.find(id); if (it != res.end() && it->second.img && !it->second.depth) { std::vector<std::uint8_t> px; const u32 w_ = it->second.w, h_ = it->second.h, fm = it->second.format, lv = it->second.levels; if (read_box(id, 0, 0, w_, h_, px) && !px.empty()) { double sum = 0; std::uint8_t mn = 255, mx = 0; for (auto b : px) { sum += b; mn = std::min(mn, b); mx = std::max(mx, b); } std::fprintf(stderr, "textura %u %ux%u formato %u niveles %u: media %.1f min %u max %u\n", id, w_, h_, fm, lv, sum / px.size(), mn, mx); } } } resource_destroy(id); mine.erase(id); }
      else if (cmd == 5 || cmd == 4) {
        u32 t[11]; if (!rd(fd, t, 44)) break; const u32 box[6] = {t[4], t[5], t[6], t[7], t[8], t[9]}; std::vector<std::uint8_t> data(t[10]);
        auto it = res.find(t[0]); const u32 punto = it != res.end() && it->second.target ? bpp(it->second.format) : 1;
        if (cmd == 5) { if (t[10] && !rd(fd, data.data(), t[10])) break; next_level = t[1]; upload(t[0], box, t[2] ? t[2] : box[3] * punto, data.data(), data.size()); ++puts; }
        else {
          std::vector<std::uint8_t> px; ++gets;
          if (read_box(t[0], box[0], box[1], box[3], std::max<u32>(1, box[4]), px)) {   // filas seguidas -> con el paso que pide el programa
            const size_t fila = px.size() / std::max<u32>(1, box[4]), paso = t[2] ? t[2] : fila;
            for (u32 y = 0; y < std::max<u32>(1, box[4]); ++y) if (y * paso + fila <= data.size()) std::memcpy(data.data() + y * paso, px.data() + y * fila, fila);
          }
          if (t[10] && !wr(fd, data.data(), t[10])) break;
        }
      }
      else if (cmd == 6) { std::vector<std::uint8_t> c(size_t(len) * 4); if (len && !rd(fd, c.data(), c.size())) break; submit(ctx, c.data(), c.size()); ++subs; }
      else if (cmd == 7) { u32 b[2]; if (!rd(fd, b, 8)) break; u32 r[3] = {1, 7, 0}; if (!wr(fd, r, 12)) break; }
      else { std::vector<std::uint8_t> skip(size_t(len) * 4); if (len && !rd(fd, skip.data(), skip.size())) break; ++unknown_orders; }
    }
    close(fd);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "programa %u: %.1f s, %llu dibujos, %llu envios, %llu subidas, %llu lecturas, borrados %llu, copias %llu+%llu, saltados %llu, recetas %zu%s%s\n", ctx, secs,
                 (unsigned long long)(draws - d0), (unsigned long long)subs, (unsigned long long)puts, (unsigned long long)gets, (unsigned long long)clears, (unsigned long long)blits, (unsigned long long)copies,
                 (unsigned long long)skipped, pipelines.size(), broken ? " | DETENIDO: " : "", broken ? broken_why.c_str() : "");
    if (!skip_at.empty()) { std::fprintf(stderr, "   saltos por linea:"); for (auto& [l, n] : skip_at) std::fprintf(stderr, " %d=%llu", l, (unsigned long long)n); std::fprintf(stderr, "\n"); skip_at.clear(); }
    if (const char* out = std::getenv("PUENTE_SOMBREADORES")) { std::ofstream o(out); for (size_t i = 0; i < own.size(); ++i) o << "=== " << i << (own[i].vertex ? " VERT" : " FRAG") << "\n" << own[i].text << "\n"; }
    if (std::getenv("PUENTE_TRAZA")) for (u32 id : mine) { auto it = res.find(id); if (it == res.end() || !it->second.img || it->second.depth) continue; std::vector<std::uint8_t> px; const u32 w_ = it->second.w, h_ = it->second.h, fm = it->second.format, lv = it->second.levels; if (read_box(id, 0, 0, w_, h_, px) && !px.empty()) { double sum = 0; std::uint8_t mn = 255, mx = 0; for (auto b : px) { sum += b; mn = std::min(mn, b); mx = std::max(mx, b); } std::fprintf(stderr, "textura %u %ux%u formato %u niveles %u: media %.1f min %u max %u\n", id, w_, h_, fm, lv, sum / px.size(), mn, mx); } }
    for (u32 id : mine) resource_destroy(id);
    context_destroy(ctx);
    if (std::getenv("PUENTE_UNA")) break;
  }
  unlink(path); return 0;
}
