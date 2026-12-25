// Banco de pruebas del motor OpenGL Mundo X: programas OpenGL reales de este servidor le hablan al motor
// por un zócalo (el mismo idioma virgl que usa Reverse D Linux), sin pasar por la máquina emulada.
// Atiende a varios programas (y a varios contextos del mismo programa) a la vez, uno a uno por mensaje.
//   ./puente_prueba [zocalo]      y en otra terminal:  LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=virpipe glxgears
#include "motor_gl.hpp"
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <csignal>
using namespace mundox_gl::motor;
static bool rd(int fd, void* b, size_t n) { auto* p = static_cast<std::uint8_t*>(b); while (n) { ssize_t r = read(fd, p, n); if (r <= 0) return false; p += r; n -= size_t(r); } return true; }
static bool wr(int fd, const void* b, size_t n) { auto* p = static_cast<const std::uint8_t*>(b); while (n) { ssize_t r = write(fd, p, n); if (r <= 0) return false; p += r; n -= size_t(r); } return true; }
struct Cliente { int fd; u32 ctx; std::set<u32> mine; std::uint64_t d0, subs = 0, puts = 0, gets = 0; std::chrono::steady_clock::time_point t0; };
static std::vector<std::uint8_t> caps;
static const bool traza = std::getenv("PUENTE_TRAZA") != nullptr;
// Un mensaje entero de un programa. false = se fue.
static bool mensaje(Cliente& c) {
  u32 h[2]; if (!rd(c.fd, h, 8)) return false;
  const u32 len = h[0], cmd = h[1]; res_base = c.ctx << 20;
  if (cmd == 8) { std::vector<char> name(len); if (len && !rd(c.fd, name.data(), len)) return false; }                 // CREATE_RENDERER (largo en bytes)
  else if (cmd == 10) { }                                                                                               // PING: sin respuesta = protocolo básico
  else if (cmd == 1 || cmd == 9) { const u32 n = cmd == 1 ? mundox_gl::kCapsV1 : mundox_gl::kCapsV2; u32 r[2] = {n + 1, cmd == 1 ? 1u : 2u}; if (!wr(c.fd, r, 8) || !wr(c.fd, caps.data(), n)) return false; }
  else if (cmd == 2) {
    u32 r[10]; if (!rd(c.fd, r, 40)) return false; next_levels = r[8] + 1; next_depth = r[6]; next_layers = r[7];
    if (traza) std::fprintf(stderr, "crea %u destino %u formato %u bind %x %ux%u prof %u capas %u niveles %u\n", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8] + 1);
    resource_create(rid(r[0]), r[1], r[2], r[3], r[4], r[5]); c.mine.insert(r[0]);
  }
  else if (cmd == 3) { u32 id; if (!rd(c.fd, &id, 4)) return false; resource_destroy(rid(id)); c.mine.erase(id); }
  else if (cmd == 5 || cmd == 4) {
    u32 t[11]; if (!rd(c.fd, t, 44)) return false; const u32 box[6] = {t[4], t[5], t[6], t[7], t[8], t[9]}; std::vector<std::uint8_t> data(t[10]);
    auto it = res.find(rid(t[0])); const u32 punto = it != res.end() && it->second.target ? bpp(it->second.format) : 1;
    if (cmd == 5) { if (t[10] && !rd(c.fd, data.data(), t[10])) return false; next_level = t[1]; upload(rid(t[0]), box, t[2] ? t[2] : box[3] * punto, data.data(), data.size()); ++c.puts; }
    else {
      std::vector<std::uint8_t> px; ++c.gets;
      if (read_box(rid(t[0]), box[0], box[1], box[3], std::max<u32>(1, box[4]), px)) {   // filas seguidas -> con el paso que pide el programa
        const size_t fila = px.size() / std::max<u32>(1, box[4]), paso = t[2] ? t[2] : fila;
        for (u32 y = 0; y < std::max<u32>(1, box[4]); ++y) if (y * paso + fila <= data.size()) std::memcpy(data.data() + y * paso, px.data() + y * fila, fila);
      }
      if (t[10] && !wr(c.fd, data.data(), t[10])) return false;
    }
  }
  else if (cmd == 6) { std::vector<std::uint8_t> b(size_t(len) * 4); if (len && !rd(c.fd, b.data(), b.size())) return false; submit(c.ctx, b.data(), b.size()); ++c.subs; }
  else if (cmd == 7) { u32 b[2]; if (!rd(c.fd, b, 8)) return false; u32 r[3] = {1, 7, 0}; if (!wr(c.fd, r, 12)) return false; }
  else { std::vector<std::uint8_t> skip(size_t(len) * 4); if (len && !rd(c.fd, skip.data(), skip.size())) return false; }
  return true;
}
int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "/tmp/.virgl_test"; signal(SIGPIPE, SIG_IGN);
  recipe_limit = 48; shapes_limit = 24u << 20;   // en el banco pasan miles de programas: se sueltan pronto
  spv_dir = "-"; if (!start()) { std::fprintf(stderr, "sin motor: %s\n", broken_why.c_str()); return 2; }
  for (const auto& run : mundox_gl::kCapsRuns) caps.insert(caps.end(), run[0], std::uint8_t(run[1]));
  int ls = socket(AF_UNIX, SOCK_STREAM, 0); sockaddr_un a{}; a.sun_family = AF_UNIX; std::strncpy(a.sun_path, path, sizeof a.sun_path - 1); unlink(path);
  if (bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a) || listen(ls, 64)) { perror("zocalo"); return 1; }
  std::fprintf(stderr, "motor listo en %s\n", path);
  std::vector<Cliente> cs; u32 next_ctx = 1; const bool callado = std::getenv("PUENTE_CALLADO") != nullptr; bool una_hecha = false;
  for (;;) {
    std::vector<pollfd> pf; pf.push_back({ls, POLLIN, 0}); for (auto& c : cs) pf.push_back({c.fd, POLLIN, 0});
    if (poll(pf.data(), pf.size(), -1) < 0) break;
    for (size_t i = cs.size(); i-- > 0;) if (pf[i + 1].revents) {
      Cliente& c = cs[i];
      if (mensaje(c)) continue;
      close(c.fd); res_base = c.ctx << 20;
      if (!callado) {
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - c.t0).count();
        std::fprintf(stderr, "programa %u: %.1f s, %llu dibujos, %llu envios, %llu subidas, %llu lecturas, borrados %llu, copias %llu+%llu, saltados %llu, recetas %zu%s%s\n", c.ctx, secs,
                     (unsigned long long)(draws - c.d0), (unsigned long long)c.subs, (unsigned long long)c.puts, (unsigned long long)c.gets, (unsigned long long)clears, (unsigned long long)blits, (unsigned long long)copies,
                     (unsigned long long)skipped, pipelines.size(), broken ? " | DETENIDO: " : "", broken ? broken_why.c_str() : "");
        if (!skip_at.empty()) { std::fprintf(stderr, "   saltos por linea:"); for (auto& [l, n] : skip_at) std::fprintf(stderr, " %d=%llu", l, (unsigned long long)n); std::fprintf(stderr, "\n"); skip_at.clear(); }
      }
      if (const char* out = std::getenv("PUENTE_SOMBREADORES")) { std::ofstream o(out); for (size_t k = 0; k < own.size(); ++k) o << "=== " << k << (own[k].vertex ? " VERT" : " FRAG") << "\n" << own[k].text << "\n"; }
      for (u32 id : c.mine) resource_destroy(rid(id));
      context_destroy(c.ctx); cs.erase(cs.begin() + i); una_hecha = true;
    }
    if (pf[0].revents) { int fd = accept(ls, nullptr, nullptr); if (fd >= 0) { Cliente c; c.fd = fd; c.ctx = next_ctx++; c.d0 = draws; c.t0 = std::chrono::steady_clock::now(); cs.push_back(c); } }
    if (std::getenv("PUENTE_UNA") && una_hecha && cs.empty()) break;
    if (broken && std::getenv("PUENTE_SALIR_SI_ROTO")) break;
  }
  unlink(path); return broken ? 3 : 0;
}
