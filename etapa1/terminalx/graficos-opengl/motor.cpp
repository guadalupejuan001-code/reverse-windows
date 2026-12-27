// Reproduce una grabación virgl (flujo.bin) con el motor OpenGL Mundo X y saca la pantalla a una imagen.
//   motor flujo.bin sombreadores.txt carpeta_spv|- salida.ppm [hasta_envio]   ("-" = traductor propio de sombreadores)
#include "motor_gl.hpp"
#include <random>
using namespace mundox_gl::motor;
int main(int argc, char** argv) {
  if (argc < 5) { std::fprintf(stderr, "uso: motor flujo.bin sombreadores.txt carpeta_spv|- salida.ppm [hasta_envio]\n"); return 1; }
  spv_dir = argv[3]; const long until = argc > 5 ? std::atol(argv[5]) : -1;
  { std::ifstream f(argv[2]); std::string line, cur; int n = -1; bool have = false;
    auto flush = [&] { if (have) { while (!cur.empty() && cur.back() == '\n') cur.pop_back(); cur += "\n"; shader_index[cur] = n; } };
    while (std::getline(f, line)) { if (line.rfind("=== tipo", 0) == 0) { flush(); ++n; cur.clear(); have = true; } else if (have) cur += line + "\n"; }
    flush(); }
  lineal = std::getenv("MOTOR_LINEAL") != nullptr;
  if (!start()) { std::fprintf(stderr, "sin Vulkan\n"); return 2; }
  std::FILE* f = std::fopen(argv[1], "rb"); if (!f) return 1;
  const bool directa = std::getenv("MOTOR_PANTALLA") != nullptr; salida().prueba = directa;
  const bool sucio = std::getenv("MOTOR_SUCIO") != nullptr; std::vector<std::uint8_t> pantalla; std::uint64_t puntos_leidos = 0, puntos_enteros = 0;
  const bool fuzz = std::getenv("MOTOR_FUZZ") != nullptr; const unsigned fuzz_rate = std::getenv("MOTOR_FUZZ_CADA") ? std::atoi(std::getenv("MOTOR_FUZZ_CADA")) : 40; std::mt19937 rng(fuzz ? std::atoi(std::getenv("MOTOR_FUZZ")) : 0);
  u32 scanout = 0; long submits = 0; std::uint64_t uploads = 0, downloads = 0, freed = 0;
  for (;;) {
    int tipo = std::fgetc(f); u32 ncab, ndat;
    if (tipo == EOF || std::fread(&ncab, 4, 1, f) != 1 || std::fread(&ndat, 4, 1, f) != 1) break;
    std::vector<std::uint8_t> cab(ncab), dat(ndat);
    if (ncab && std::fread(cab.data(), 1, ncab, f) != ncab) break;
    if (ndat && std::fread(dat.data(), 1, ndat, f) != ndat) break;
    if (tipo == 'R') { u32 r[11] = {}; std::memcpy(r, cab.data(), std::min<size_t>(44, ncab)); resource_create(r[0], r[1], r[2], r[3], r[4], r[5]); }
    else if (tipo == 'U') { u32 id = 0; std::memcpy(&id, cab.data(), std::min<size_t>(4, ncab)); resource_destroy(id); ++freed; }
    else if (tipo == 'T') { u32 box[6]; std::memcpy(box, cab.data(), 24); u32 rid, paso; std::memcpy(&rid, cab.data() + 32, 4); std::memcpy(&paso, cab.data() + 40, 4); upload(rid, box, paso, dat.data(), dat.size()); ++uploads; }
    else if (tipo == 'F') ++downloads;
    else if (tipo == 'O') { u32 r[6] = {}; std::memcpy(r, cab.data(), std::min<size_t>(24, ncab)); if (r[5]) scanout = r[5]; }
    if (fuzz && (tipo == 'S' || tipo == 'T' || tipo == 'R') && (rng() % fuzz_rate) == 0) {
      // fuzzing: Linux puede mandar cualquier cosa; el motor no debe caerse nunca
      auto& v = (tipo == 'S' && !dat.empty()) ? dat : cab;
      for (int k = 0, n = 1 + rng() % 4; k < n && v.size() >= 4; ++k) { const size_t at = (rng() % (v.size() / 4)) * 4; u32 x = (rng() % 3 == 0) ? 0xffffffffu : (rng() % 3 == 0 ? 0u : u32(rng())); std::memcpy(v.data() + at, &x, 4); }
      if (tipo == 'S' && (rng() % 5) == 0 && dat.size() > 8) dat.resize((rng() % (dat.size() / 4)) * 4);
    }
    else if (tipo == 'S') {
      u32 ctx; std::memcpy(&ctx, cab.data(), 4); submit(ctx, dat.data(), dat.size());
      if (directa && scanout) { if (!salida().encendida) salida_enciende(scanout); u32 sw = 0, sh = 0; if (size_of(scanout, sw, sh)) salida_muestra(scanout, 0, 0, sw, sh); }   // como en el teléfono: cada cuadro va directo a la pantalla
      if (sucio && scanout) {   // como la tarjeta: tras cada envío, traer a la pantalla sólo lo que cambió
        u32 sw = 0, sh = 0;
        if (size_of(scanout, sw, sh)) { if (pantalla.size() != size_t(sw) * sh * 4) pantalla.assign(size_t(sw) * sh * 4, 0); puntos_leidos += read_changed(scanout, 0, 0, sw, sh, pantalla.data(), size_t(sw) * 4); puntos_enteros += std::uint64_t(sw) * sh; }
      }
      if (until >= 0 && ++submits >= until) break;
    }
  }
  if (spv_dir == "-") std::fprintf(stderr, "sombreadores traducidos aqui %llu, reconocidos sin traducir %llu\n", (unsigned long long)own_translated, (unsigned long long)own_recalled);
  std::fprintf(stderr, "dibujos %llu, saltados %llu, recetas aprendidas %zu, subidas %llu, bajadas %llu, recursos soltados %llu, pantalla = recurso %u\n", (unsigned long long)draws, (unsigned long long)skipped, pipelines.size(), (unsigned long long)uploads, (unsigned long long)downloads, (unsigned long long)freed, scanout);
  std::fprintf(stderr, "esperas a la grafica: por leer %llu, por bufer en uso %llu, por corriente llena %llu, modo lineal %llu; versiones de bufer %llu (reutilizadas %llu)\n", (unsigned long long)waits_read, (unsigned long long)waits_buffer, (unsigned long long)waits_full, (unsigned long long)waits_lineal, (unsigned long long)versions, (unsigned long long)versions_reused);
  std::fprintf(stderr, "cache: superficies por forma %llu reconocidas / %llu nuevas; contenido de dibujo %llu reconocidos / %llu nuevos; subidas por el tramo unico %llu (grandes aparte %llu)\n", (unsigned long long)shape_hits, (unsigned long long)shape_new, (unsigned long long)content_hits, (unsigned long long)content_new, (unsigned long long)stage_uses, (unsigned long long)stage_big);
  if (broken) std::fprintf(stderr, "motor detenido: %s\n", broken_why.c_str());
  u32 w = 0, h = 0; std::vector<std::uint8_t> px;
  if (!size_of(scanout, w, h) || !read_box(scanout, 0, 0, w, h, px)) { std::fprintf(stderr, "sin pantalla\n"); return 6; }
  if (directa) std::fprintf(stderr, "pantalla directa: %s\n", salida_json().c_str());
  if (sucio) {
    size_t distintos = 0; if (pantalla.size() == px.size()) { for (size_t i = 0; i < px.size(); i += 4) if (std::memcmp(&px[i], &pantalla[i], 4)) ++distintos; } else distintos = size_t(-1);
    std::fprintf(stderr, "lectura por cambios: %.1f MB traidos en vez de %.1f MB (%.1f %%), lecturas ahorradas %llu; pantalla acumulada vs lectura entera: %zu puntos distintos\n",
                 puntos_leidos * 4 / 1048576.0, puntos_enteros * 4 / 1048576.0, puntos_enteros ? 100.0 * puntos_leidos / puntos_enteros : 0.0, (unsigned long long)reads_saved, distintos);
  }
  std::FILE* o = std::fopen(argv[4], "wb"); std::fprintf(o, "P6\n%u %u\n255\n", w, h);
  for (size_t i = 0; i < size_t(w) * h; ++i) { const std::uint8_t* p = px.data() + i * 4; std::fputc(p[2], o); std::fputc(p[1], o); std::fputc(p[0], o); }
  std::fclose(o);
  return 0;
}
