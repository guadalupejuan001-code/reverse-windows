// Caudal of each payload mover on this host, by transfer size, and of several
// lanes at once. Prints one line per size; every mover is checked for exact
// bytes. Use --quick for the short plan the device diagnostic runs.
#include "bus_caudal_probe.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
  try {
    namespace caudal = reverse_windows::bus_caudal;
    caudal::Plan plan;
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
      if (!std::strcmp(argv[i], "--quick")) quick = true;
      else throw std::invalid_argument(std::string("unknown argument: ") + argv[i]);
    }
    if (!quick) {
      plan.sizes = {4, 8, 32, 50, 64, 128, 145, 160, 200, 256, 512, 1024, 4096, 65536, std::size_t{1} << 20,
                    std::size_t{16} << 20};
      plan.lanes = {1, 2, 4};
      plan.bytes_per_sample = std::size_t{256} << 20;
      plan.lane_bytes = std::size_t{16} << 20;
      plan.rounds = 5;
    }
    const auto result = caudal::measure(plan);
    for (const auto& row : result.rows)
      std::cout << "BUS_CAUDAL bytes=" << row.bytes << " host=" << row.host << " bus256=" << row.bus256
                << " bus512=" << row.bus512 << " selected=" << row.selected << " basis256=" << row.basis256
                << " basis512=" << row.basis512 << " MiB/s\n";
    for (const auto& lanes : result.lanes)
      std::cout << "BUS_CAUDAL_LANES lanes=" << lanes.lanes << " bytes=" << result.lane_bytes
                << " host=" << lanes.host << " bus512=" << lanes.bus512 << " MiB/s\n";
    std::cout << "BUS_CAUDAL_LIMIT bulk512_limit_bytes=" << result.bulk512_limit << '\n';
    result.write_json(std::cout);
    std::cout << '\n';
    if (!result.exact) throw std::runtime_error("a mover changed the bytes");
    // The limit is a choice between two movers that both move exact bytes;
    // it must stay within what was measured.
    if (result.bulk512_limit < cosmic_pc::ram_bus::kInlineBurstBytes ||
        result.bulk512_limit > std::max(plan.sizes.back(), cosmic_pc::ram_bus::kInlineBurstBytes))
      throw std::runtime_error("the bulk limit left the measured range");
    std::cout << "BUS_CAUDAL_PASS sizes=" << result.rows.size() << " lanes=" << result.lanes.size()
              << " selected_bits=" << cosmic_pc::ram_bus::kBeatBytes * 8 << " elapsed_us=" << result.elapsed_us << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "BUS_CAUDAL_FAIL " << error.what() << '\n';
    return 1;
  }
}
