// Laboratorio de instrucciones: los seis programas, en los tres modos, deben
// terminar con el resultado del oráculo, la memoria esperada y los mismos
// pasos retirados. En un anfitrión sin ARM64 Éter no traduce; Laplace sí actúa.
#include "../android/app/src/main/cpp/lab_engine.hpp"
#include <cstdlib>
#include <iostream>

int main() {
  unsigned failures = 0;
  for (const auto& p : lab::programs()) {
    // Small sizes: the interpreter on a CI host must finish each in seconds.
    std::uint64_t n = p.default_n / 20 ? p.default_n / 20 : 1;
    lab::run_all_modes(p, n, 60.0, nullptr, [&](const std::string& s) {
      std::cout << s << "\n";
      if (s.find("ERROR") != std::string::npos || s.find("MAL") != std::string::npos ||
          s.find("NO TERMINO") != std::string::npos || s.find("DIFIEREN") != std::string::npos)
        ++failures;
    });
  }
  // A wrong oracle must be caught: the check is not a tautology.
  const auto& sum = lab::programs()[0];
  auto r = lab::run(sum, 1000, lab::Mode::Interprete, 30.0);
  if (!(r.finished && r.result_ok && r.rax == 500500)) ++failures;
  std::cout << (failures ? "LAB_ENGINE_FAIL failures=" : "LAB_ENGINE_PASS programs=") 
            << (failures ? failures : lab::programs().size()) << "\n";
  return failures ? 1 : 0;
}
