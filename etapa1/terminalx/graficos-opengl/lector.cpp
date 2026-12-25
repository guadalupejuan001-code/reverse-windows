// Motor OpenGL Mundo X (camino A), paso 1: lector de la grabación y máquina de estado de las
// órdenes virgl que usa el escritorio. Mide cuánto de lo que manda Linux es repetido.
extern "C" {
#include "../virglrenderer-1.0.0/src/virgl_hw.h"
#include "../virglrenderer-1.0.0/src/virgl_protocol.h"
}
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
using u32 = std::uint32_t;
struct Estado {
  std::map<u32, std::vector<u32>> objetos[16];   // por tipo: asa -> palabras con que se creó
  u32 atado[16] = {};                             // objeto atado por tipo (blend, dsa, rasterizer, vertex elements)
  u32 sombreador[6] = {};
  std::vector<u32> marco, visor, tijera, vertices, indice, color;
  std::map<std::pair<u32, u32>, std::vector<u32>> vistas, muestreadores, constantes;
};
int main(int argc, char** argv) {
  FILE* f = fopen(argc > 1 ? argv[1] : "../grabado/flujo.bin", "rb");
  if (!f) return 1;
  std::map<u32, Estado> ctxs;
  std::map<u32, std::array<u32, 11>> superficies;
  std::uint64_t ordenes = 0, repetidas = 0, dibujos = 0, desconocidas = 0, envios = 0, subidas = 0, bytes_subidos = 0;
  std::map<unsigned, std::uint64_t> por_orden, rep_orden;
  std::set<std::vector<u32>> estados_de_dibujo, marcos, por_formato;
  std::map<std::vector<u32>, std::uint64_t> crea_superficie;
  for (;;) {
    int tipo = fgetc(f); u32 ncab, ndat;
    if (tipo == EOF || fread(&ncab, 4, 1, f) != 1 || fread(&ndat, 4, 1, f) != 1) break;
    std::vector<std::uint8_t> cab(ncab), dat(ndat);
    if (ncab && fread(cab.data(), 1, ncab, f) != ncab) break;
    if (ndat && fread(dat.data(), 1, ndat, f) != ndat) break;
    if (tipo == 'R') { std::array<u32, 11> r{}; memcpy(r.data(), cab.data(), std::min<size_t>(44, ncab)); superficies[r[0]] = r; continue; }
    if (tipo == 'T') { ++subidas; bytes_subidos += ndat; continue; }
    if (tipo != 'S') continue;
    ++envios;
    u32 ctx; memcpy(&ctx, cab.data(), 4);
    auto& e = ctxs[ctx];
    std::vector<u32> w(ndat / 4); memcpy(w.data(), dat.data(), w.size() * 4);
    for (size_t at = 0; at < w.size();) {
      const u32 head = w[at], cmd = head & 0xff, obj = (head >> 8) & 0xff, len = head >> 16;
      if (at + 1 + len > w.size()) break;
      const u32* p = &w[at];  // p[1..len] son las palabras de la orden
      std::vector<u32> cuerpo(p + 1, p + 1 + len);
      ++ordenes; ++por_orden[cmd];
      auto fija = [&](std::vector<u32>& donde, const std::vector<u32>& v) { if (donde == v) { ++repetidas; ++rep_orden[cmd]; } else donde = v; };
      switch (cmd) {
        case VIRGL_CCMD_CREATE_OBJECT:
          if (obj == VIRGL_OBJECT_SURFACE && len >= 2) ++crea_superficie[std::vector<u32>(p + 2, p + 1 + len)];
          e.objetos[obj & 15][p[1]] = cuerpo; break;
        case VIRGL_CCMD_DESTROY_OBJECT: e.objetos[obj & 15].erase(p[1]); break;
        case VIRGL_CCMD_BIND_OBJECT: if (e.atado[obj & 15] == p[1]) { ++repetidas; ++rep_orden[cmd]; } e.atado[obj & 15] = p[1]; break;
        case VIRGL_CCMD_BIND_SHADER: if (len >= 2 && p[2] < 6) { if (e.sombreador[p[2]] == p[1]) { ++repetidas; ++rep_orden[cmd]; } e.sombreador[p[2]] = p[1]; } break;
        case VIRGL_CCMD_SET_FRAMEBUFFER_STATE: fija(e.marco, cuerpo); break;
        case VIRGL_CCMD_SET_VIEWPORT_STATE: fija(e.visor, cuerpo); break;
        case VIRGL_CCMD_SET_SCISSOR_STATE: fija(e.tijera, cuerpo); break;
        case VIRGL_CCMD_SET_VERTEX_BUFFERS: fija(e.vertices, cuerpo); break;
        case VIRGL_CCMD_SET_INDEX_BUFFER: fija(e.indice, cuerpo); break;
        case VIRGL_CCMD_SET_BLEND_COLOR: fija(e.color, cuerpo); break;
        case VIRGL_CCMD_SET_SAMPLER_VIEWS: if (len >= 2) fija(e.vistas[{p[1], p[2]}], cuerpo); break;
        case VIRGL_CCMD_BIND_SAMPLER_STATES: if (len >= 2) fija(e.muestreadores[{p[1], p[2]}], cuerpo); break;
        case VIRGL_CCMD_SET_CONSTANT_BUFFER: if (len >= 2) fija(e.constantes[{p[1], p[2]}], cuerpo); break;
        case VIRGL_CCMD_DRAW_VBO: {
          ++dibujos;
          // Lo que decide el "pipeline" de Vulkan: sombreadores, mezcla, rasterizado, profundidad, elementos de vértice, modo y formato del marco.
          std::vector<u32> k = {e.sombreador[0], e.sombreador[1], e.atado[VIRGL_OBJECT_BLEND], e.atado[VIRGL_OBJECT_RASTERIZER], e.atado[VIRGL_OBJECT_DSA], e.atado[VIRGL_OBJECT_VERTEX_ELEMENTS], len >= 3 ? p[3] : 0};
          // El marco por lo que ES (recurso, formato, nivel), no por el asa, que Linux recrea cada vez.
          std::vector<u32> m, fmt;
          for (size_t i = 1; i < e.marco.size(); ++i) {
            auto it = e.objetos[VIRGL_OBJECT_SURFACE].find(e.marco[i]);
            if (it != e.objetos[VIRGL_OBJECT_SURFACE].end() && it->second.size() >= 3) { m.insert(m.end(), it->second.begin() + 1, it->second.end()); fmt.push_back(it->second[2]); }
            else { m.push_back(0); fmt.push_back(0); }
          }
          auto k2 = k; k2.insert(k2.end(), fmt.begin(), fmt.end());
          estados_de_dibujo.insert(k2); marcos.insert(m);
          por_formato.insert(fmt);
          break;
        }
        case VIRGL_CCMD_SET_SUB_CTX: case VIRGL_CCMD_CREATE_SUB_CTX: case VIRGL_CCMD_SET_POLYGON_STIPPLE: case VIRGL_CCMD_LINK_SHADER: break;
        default: ++desconocidas; break;
      }
      at += 1 + len;
    }
  }
  std::uint64_t sup_total = 0, sup_dist = crea_superficie.size();
  for (auto& [k, n] : crea_superficie) sup_total += n;
  printf("envios %llu, ordenes %llu, dibujos %llu, fuera de las 18: %llu\n", (unsigned long long)envios, (unsigned long long)ordenes, (unsigned long long)dibujos, (unsigned long long)desconocidas);
  printf("ordenes de estado que repiten el valor que ya estaba: %llu (%.1f%% de todas)\n", (unsigned long long)repetidas, 100.0 * repetidas / ordenes);
  for (auto& [c, n] : rep_orden) printf("  orden %u: repetidas %llu de %llu\n", c, (unsigned long long)n, (unsigned long long)por_orden[c]);
  printf("superficies de dibujo creadas %llu, distintas %llu\n", (unsigned long long)sup_total, (unsigned long long)sup_dist);
  printf("estados de dibujo distintos (pipelines) %zu, marcos distintos %zu\n", estados_de_dibujo.size(), marcos.size());
  printf("combinaciones de formato del marco: %zu\n", por_formato.size());
  printf("recursos %zu, subidas %llu, %.1f MB\n", superficies.size(), (unsigned long long)subidas, bytes_subidos / 1e6);
}
