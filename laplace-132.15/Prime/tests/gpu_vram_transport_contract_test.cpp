#include "graphics_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace {
using reverse_windows::GpuVram;
using reverse_windows::vram_bus::Stats;
std::uint64_t checks = 0;
void require(bool value, const char* why) {
  ++checks;
  if (!value) throw std::runtime_error(why);
}
struct Temporary {
  std::filesystem::path path;
  Temporary() {
    auto name = (std::filesystem::temp_directory_path() / "prime-vram-contract-XXXXXX").string();
    require(mkdtemp(name.data()) != nullptr, "mkdtemp");
    path = name;
  }
  ~Temporary() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
std::uint64_t categories(const Stats& s) {
  return s.beat512_bytes + s.tail_bytes + s.bulk_bytes + s.overlap_bytes + s.baseline_bytes;
}
void test() {
  Temporary tmp;
  GpuVram vram(tmp.path / "contract.rqvd");
  std::vector<std::uint8_t> input(8192);
  for (std::size_t i = 0; i < input.size(); ++i) input[i] = std::uint8_t((i * 173) ^ (i >> 3));
  require(vram.write(0, input.data(), input.size()) == GpuVram::Result::Complete, "initial durable write");
  const auto journal = vram.journal_bytes(), commits = vram.commits();
  const auto backend_reads = vram.backend_reads();
  std::uint64_t phase_calls[2]{}, phase_bytes[2]{};
  for (unsigned phase = 0; phase < 2; ++phase) {
    const bool enabled = phase != 0;
    vram.set_bus512_enabled(enabled);
    require(vram.bus512_enabled() == (enabled && GpuVram::bus512_compiled()), "runtime opt-in selection");
    const Stats start = vram.bus_stats();
    for (std::size_t count : {0U, 1U, 4U, 8U, 16U, 31U, 32U, 33U, 47U, 63U, 64U,
                              65U, 95U, 96U, 127U, 128U, 129U, 257U, 4096U}) {
      for (std::size_t offset : {std::size_t{0}, std::size_t{1}, std::size_t{7}, input.size() - count}) {
        std::vector<std::uint8_t> got(count + 32, 0xa6), expected = got;
        std::copy_n(input.data() + offset, count, expected.data() + 13);
        const Stats before = vram.bus_stats();
        require(vram.read(offset, got.data() + 13, count) == GpuVram::Result::Complete, "resident read");
        require(got == expected, "resident read bytes or destination guards changed");
        const Stats after = vram.bus_stats();
        if (GpuVram::bus512_compiled()) {
          require(after.calls - before.calls == (count != 0), "runtime policy call accounting differs");
          require(after.bytes - before.bytes == count, "runtime policy payload accounting differs");
          require(categories(after) - categories(before) == count, "payload category conservation");
          require(after.baseline_bytes - before.baseline_bytes == (enabled ? 0 : count), "runtime route descriptor");
        } else {
          require(after.calls == 0 && after.bytes == 0 && categories(after) == 0, "default build acquired transport counters");
        }
      }
    }
    const Stats end = vram.bus_stats();
    phase_calls[phase] = end.calls - start.calls;
    phase_bytes[phase] = end.bytes - start.bytes;
  }
  require(phase_calls[0] == phase_calls[1] && phase_bytes[0] == phase_bytes[1], "ON/OFF accounting is asymmetric");
  require(vram.backend_reads() == backend_reads, "test stopped using resident payload path");
  require(vram.journal_bytes() == journal && vram.commits() == commits, "resident reads changed durable data");
  if (GpuVram::bus512_compiled()) {
    require(phase_calls[0] != 0 && phase_bytes[0] != 0, "experimental policies were not exercised");
    require(vram.bus_stats().baseline_bytes != 0 && vram.bus_stats().beat512_bytes != 0,
            "enabled and disabled route descriptors not exercised");
  }
  vram.reset();
  require(vram.bus_stats().calls == 0 && vram.bus_stats().bytes == 0 && categories(vram.bus_stats()) == 0,
          "reset kept stale transport statistics");
}
} // namespace

int main() {
  try {
    test();
    std::cout << "GPU_VRAM_TRANSPORT_CONTRACT_PASS checks=" << checks
              << " experimental_compiled=" << GpuVram::bus512_compiled() << '\n';
  } catch (const std::exception& error) {
    std::cerr << "GPU_VRAM_TRANSPORT_CONTRACT_FAIL " << error.what() << '\n';
    return 1;
  }
}
