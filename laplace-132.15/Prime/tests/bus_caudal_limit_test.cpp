// The rule that turns a caudal measurement into the longest transfer the
// 512-bit bulk mover carries, on measurements written by hand.
#include "bus_caudal_probe.hpp"

#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
namespace caudal = reverse_windows::bus_caudal;
unsigned scenarios = 0;

struct Rung { std::size_t bytes; std::uint64_t host, bus512; };

caudal::Result measurement(std::initializer_list<Rung> rungs, std::uint64_t lanes_host, std::uint64_t lanes_bus512) {
  caudal::Result result;
  for (const auto& rung : rungs) {
    caudal::Row row;
    row.bytes = rung.bytes; row.host = rung.host; row.bus512 = rung.bus512;
    result.rows.push_back(row);
  }
  result.lane_bytes = std::size_t{1} << 20;
  caudal::Lanes one, four;
  one.lanes = 1; one.host = 1000; one.bus512 = 1000;
  four.lanes = 4; four.host = lanes_host; four.bus512 = lanes_bus512;
  result.lanes = {one, four};
  return result;
}

void expect(const char* what, const caudal::Result& result, std::size_t limit) {
  ++scenarios;
  const auto chosen = caudal::choose_bulk512_limit(result);
  if (chosen != limit)
    throw std::runtime_error(std::string(what) + ": chose " + std::to_string(chosen) + ", expected " + std::to_string(limit));
}
}  // namespace

int main() {
  try {
    constexpr std::size_t burst = cosmic_pc::ram_bus::kInlineBurstBytes, mib = std::size_t{1} << 20;
    // The host's copy wins from the first rung: the bulk mover carries nothing.
    expect("host wins everywhere", measurement({{8, 100, 400}, {64, 100, 400}, {160, 100, 100}, {256, 100, 200}}, 1, 1), burst);
    // A win below the margin is not a win.
    expect("under the margin", measurement({{160, 1000, 1029}, {256, 1000, 2000}}, 1, 1), burst);
    expect("exactly the margin", measurement({{160, 1000, 1030}, {256, 1000, 900}}, 1, 1), 160 + (256 - 160) / 2);
    // What the ARM64 runner measured: faster to 255 bytes, slower from 1 KiB.
    expect("wins a window", measurement({{64, 21494, 21945}, {160, 30000, 38000}, {256, 42638, 42325},
                                         {1024, 73288, 66904}, {4096, 87723, 78492}}, 81379, 43601), 208);
    expect("wins to the middle", measurement({{160, 100, 120}, {256, 100, 120}, {1024, 100, 120}, {4096, 100, 90},
                                              {65536, 100, 200}}, 1, 1), 1024 + (4096 - 1024) / 2);
    // Every rung won, and the largest one holds with every lane busy.
    expect("wins everywhere", measurement({{160, 100, 120}, {256, 100, 120}, {65536, 100, 120}, {mib, 100, 120}},
                                          1000, 1100), mib);
    // Every rung won alone, but four lanes at once carry less: stop a rung below.
    expect("loses with lanes busy", measurement({{160, 100, 120}, {256, 100, 120}, {65536, 100, 120}, {mib, 100, 120}},
                                                1000, 700), 65536);
    // The lanes only decide the rung they were measured at.
    expect("lanes above the limit", measurement({{160, 100, 120}, {256, 100, 120}, {65536, 100, 90}}, 1000, 10),
           256 + (65536 - 256) / 2);
    // A rung that could not be timed never counts as a win.
    expect("unmeasured host", measurement({{160, 0, 500}, {256, 100, 200}}, 1, 1), burst);
    expect("no rungs", measurement({{8, 100, 400}, {64, 100, 400}}, 1, 1), burst);

    // A real measurement stays inside what it measured, and never changes bytes.
    const auto real = caudal::measure();
    ++scenarios;
    if (!real.exact) throw std::runtime_error("a mover changed the bytes");
    if (real.bulk512_limit < burst || real.bulk512_limit > mib)
      throw std::runtime_error("the measured limit left the measured range");
    std::cout << "BUS_CAUDAL_LIMIT_PASS scenarios=" << scenarios << " measured_limit=" << real.bulk512_limit << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "BUS_CAUDAL_LIMIT_FAIL " << error.what() << '\n';
    return 1;
  }
}
