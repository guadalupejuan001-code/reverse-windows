// tgsi2spv sombreadores.txt carpeta : traduce cada sombreador con el traductor propio y escribe sNN.{vert,frag}.spv
#include "tgsi_spirv.hpp"
#include <cstdio>
#include <fstream>
int main(int argc, char** argv) {
  if (argc < 3) return 1;
  std::ifstream f(argv[1]); std::string line, cur; int n = -1, ok = 0, bad = 0; bool have = false;
  auto flush = [&] {
    if (!have) return;
    try {
      auto s = mundox_gl::TgsiSpirv::translate(cur);
      char name[512]; std::snprintf(name, sizeof name, "%s/s%02d.%s.spv", argv[2], n, s.vertex ? "vert" : "frag");
      std::ofstream o(name, std::ios::binary); o.write(reinterpret_cast<const char*>(s.spirv.data()), s.spirv.size() * 4); ++ok;
    } catch (const std::exception& e) { std::fprintf(stderr, "sombreador %d: %s\n", n, e.what()); ++bad; }
  };
  while (std::getline(f, line)) { if (line.rfind("=== tipo", 0) == 0) { flush(); ++n; cur.clear(); have = true; } else if (have) cur += line + "\n"; }
  flush(); std::printf("traducidos %d, sin traducir %d\n", ok, bad); return bad != 0;
}
