// Cobertura de Órbita sobre bucles reales: lee líneas "rip_hex peso bytes_hex".
#include "x86_orbita.hpp"
#include <cinttypes>
#include <cstdio>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
namespace o = cosmic_pc::orbita;
int main() {
  std::string line;
  std::uint64_t total = 0, ok = 0, loops = 0, ok_loops = 0;
  std::map<std::string, std::uint64_t> why;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    std::string rip_hex, hex; std::uint64_t weight = 0;
    if (!(in >> rip_hex >> weight >> hex) || hex.size() < 4) continue;
    std::vector<std::uint8_t> code;
    for (std::size_t k = 0; k + 1 < hex.size(); k += 2) code.push_back(std::uint8_t(std::stoul(hex.substr(k, 2), nullptr, 16)));
    ++loops; total += weight;
    o::Region region;
    if (code.size() <= o::Decoder::kMaxBytes && region.compile(code.data(), unsigned(code.size()), std::stoull(rip_hex, nullptr, 16))) { ok += weight; ++ok_loops; }
    else {
      std::string reason = code.size() > o::Decoder::kMaxBytes ? "tamaño" : region.reject;
      if (reason.find("soporte") != std::string::npos || reason == "prefijo") {
        const unsigned at = region.decoder.ins[region.decoder.count].begin;
        char text[32]; std::snprintf(text, sizeof text, " %02x %02x %02x", code[at], at + 1 < code.size() ? code[at + 1] : 0, at + 2 < code.size() ? code[at + 2] : 0);
        reason += text;
      }
      why[reason] += weight;
    }
  }
  std::printf("bucles=%" PRIu64 " aceptados=%" PRIu64 " peso_total=%" PRIu64 " peso_aceptado=%" PRIu64 " (%.1f%%)\n",
              loops, ok_loops, total, ok, total ? 100.0 * double(ok) / double(total) : 0.0);
  for (const auto& [reason, weight] : why) std::printf("  %5.1f%%  %s\n", 100.0 * double(weight) / double(total), reason.c_str());
}
