#include "laplace_crypto_probe.hpp"
#include <iostream>

int main() {
  // A reused host allocation is never a license to share guest memory or
  // CPU counters between signatures.
  auto m=reverse_windows::laplace_probe::guest();
  auto& c=m->cpu;
  const auto original=c.regs;
  const auto ip=c.eip;
  for (const unsigned a:{0x10000,0x22000,0x23000,0x24000,0x5e000,0x5fff8})
    c.write64(a,UINT64_MAX);
  c.regs[cosmic_pc::Cpu::EAX]=UINT64_MAX;
  m->reset();
  reverse_windows::laplace_probe::initialize_guest(*m);
  reverse_windows::laplace_probe::require(c.regs==original && c.eip==ip,"guest reset");
  for (const unsigned a:{0x10000,0x22000,0x23000,0x24000,0x5e000,0x5fff8})
    reverse_windows::laplace_probe::require(c.read64(a)==0,"stale job RAM");
  const auto report = reverse_windows::laplace_probe::report();
  std::cout << report << '\n';
  return report.find("\"ok\":false") == std::string::npos ? 0 : 1;
}
