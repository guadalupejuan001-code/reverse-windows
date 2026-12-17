// One common fixture compiled against baseline and candidate headers. This
// exercises the public C08 command path, ordinary guest RAM, durable sparse
// VRAM and owned scanout; it never calls a private copy helper directly.
#include "c08_guest_gpu.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using reverse_windows::GuestGpuC08;
using cosmic_pc::PcMachine;
using Clock = std::chrono::steady_clock;
void check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
std::uint64_t digest(const std::vector<std::uint8_t>& data) {
  std::uint64_t value = 1469598103934665603ULL;
  for (const auto byte : data) { value ^= byte; value *= 1099511628211ULL; }
  return value;
}
struct Fixture {
  std::filesystem::path directory;
  PcMachine pc{PcMachine::high_ram_address_space(64ULL << 30, true), 192U << 20};
  GuestGpuC08 gpu;
  Fixture() : directory(std::filesystem::temp_directory_path() /
        ("gpu-throughput-" + std::to_string(Clock::now().time_since_epoch().count()))),
      gpu(pc, directory / "vram.rqvd") {
    std::filesystem::create_directories(directory);
    gpu.reset();
    gpu.config_write(4, 2, 6);
  }
  ~Fixture() { std::error_code ignored; std::filesystem::remove_all(directory, ignored); }
  unsigned reg(unsigned at) { return gpu.read32(RWGPU_BAR_DEFAULT + at); }
  void put(unsigned at, unsigned value) { check(gpu.write32(RWGPU_BAR_DEFAULT + at, value), "MMIO rejected"); }
  void command(unsigned op, std::uint64_t source, std::uint64_t destination, std::size_t bytes) {
    put(RWGPU_REG_OFFSET_LO, unsigned(source)); put(RWGPU_REG_OFFSET_HI, unsigned(source >> 32));
    put(RWGPU_REG_AUX_LO, unsigned(destination)); put(RWGPU_REG_AUX_HI, unsigned(destination >> 32));
    put(RWGPU_REG_LENGTH, unsigned(bytes)); put(RWGPU_REG_LENGTH_HI, 0);
    auto ticket = reg(RWGPU_REG_COMPLETED) + 1; if (!ticket) ticket = 1;
    put(RWGPU_REG_TICKET, ticket); put(RWGPU_REG_DOORBELL, op);
    check(reg(RWGPU_REG_COMPLETED) == ticket && reg(RWGPU_REG_STATUS) == RWGPU_OK, "GPU command failed");
  }
};
void fill_distinct(std::vector<std::uint8_t>& bytes) {
  // Each aligned 64-bit counter maps bijectively through SplitMix64. Unlike
  // a short-period byte pattern this does not collapse the 64 MiB fixture
  // into a handful of repeated qSSD blocks/decoded-cache entries.
  for (std::size_t offset = 0; offset < bytes.size(); offset += sizeof(std::uint64_t)) {
    std::uint64_t word = 0x91e10da5c79e7b1dULL + offset / sizeof(std::uint64_t);
    word = (word ^ (word >> 30)) * 0xbf58476d1ce4e5b9ULL;
    word = (word ^ (word >> 27)) * 0x94d049bb133111ebULL;
    word ^= word >> 31;
    std::memcpy(bytes.data() + offset, &word, std::min(sizeof(word), bytes.size() - offset));
  }
}
void emit(const std::string& operation, std::size_t count, std::size_t offset,
          std::size_t working, std::size_t iterations, std::uint64_t elapsed,
          std::uint64_t actual, std::uint64_t expected) {
  check(actual == expected, "GPU pipeline full-byte digest differs");
  std::cout << "{\"case_id\":\"gpu/" << operation << "/" << count << "/" << offset << "/" << working
      << "\",\"operation\":\"" << operation << "\",\"count\":" << count
      << ",\"offset\":" << offset << ",\"working_set_bytes\":" << working
      << ",\"working_set_kind\":\"unique_logical_payload\",\"workload_kind\":\""
      << (operation == "vram_to_scanout" ? "repeated_resident_frame" : "distinct_stream_or_alternating_upload") << '"'
      << ",\"iterations\":" << iterations << ",\"requested_bytes\":" << count * iterations
      << ",\"elapsed_ns\":" << elapsed << ",\"checksum\":" << actual
      << ",\"expected_checksum\":" << expected << ",\"exact\":true}\n";
}
void transfers(bool smoke, std::size_t working, std::size_t count, std::size_t offset) {
  Fixture f;
  constexpr std::uint64_t source_ram = 0x200000, destination_ram = 0x8000000;
  constexpr std::uint64_t vram = 0x100000000ULL;
  const std::size_t slots = working / count;
  working = slots * count;
  std::vector<std::uint8_t> expected(working + offset);
  fill_distinct(expected);
  f.pc.cpu.memory.write_block(source_ram, expected.data(), expected.size());
  const auto iterations = slots * (smoke ? 1U : (slots == 1 ? 16U : 1U));
  constexpr std::uint64_t alternate_ram = 0x7000000;
  const bool alternating = iterations > slots;
  if (alternating) {
    auto alternate = expected;
    for (auto& byte : alternate) byte ^= 0xa5;
    f.pc.cpu.memory.write_block(alternate_ram, alternate.data(), alternate.size());
  }
  auto start = Clock::now();
  for (std::size_t i = 0; i < iterations; ++i) {
    const auto at = (i % slots) * count + offset;
    const auto source = alternating && (i / slots) % 2 ? alternate_ram : source_ram;
    f.command(RWGPU_UPLOAD, source + at, vram + at, count);
  }
  const auto upload_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  if (alternating && ((iterations - 1) / slots) % 2)
    for (auto& byte : expected) byte ^= 0xa5;
  // Allocate the write destination before the download measurement, as a
  // real already-owned guest surface. Source/destination are separate.
  std::vector<std::uint8_t> actual(working + offset, 0x5a);
  f.pc.cpu.memory.write_block(destination_ram, actual.data(), actual.size());
  start = Clock::now();
  for (std::size_t i = 0; i < iterations; ++i) {
    const auto at = (i % slots) * count + offset;
    f.command(RWGPU_DOWNLOAD, vram + at, destination_ram + at, count);
  }
  const auto download_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  f.pc.cpu.memory.read_block(destination_ram, actual.data(), actual.size());
  // Unrequested prefix is a destination guard; every requested byte in every
  // slot is included in the oracle, not merely the last operation.
  for (std::size_t i = 0; i < offset; ++i) check(actual[i] == 0x5a, "DMA prefix guard changed");
  expected.erase(expected.begin(), expected.begin() + offset);
  actual.erase(actual.begin(), actual.begin() + offset);
  const auto actual_hash = digest(actual), expected_hash = digest(expected);
  emit("ram_to_vram", count, offset, working, iterations, upload_ns, actual_hash, expected_hash);
  emit("vram_to_ram", count, offset, working, iterations, download_ns, actual_hash, expected_hash);
}
void present(bool smoke, unsigned width, unsigned height) {
  Fixture f;
  f.pc.boot_graphics_demo(width, height);
  f.pc.enable_boot_acceleration();
  for (unsigned i = 0; i < 64 && !f.pc.cpu.halted && !f.pc.cpu.fault; ++i) f.pc.run(50000);
  check(!f.pc.cpu.fault && f.pc.cpu.halted && f.pc.video_info().width == width, "display fixture failed");
  const auto count = std::size_t(width) * height * 4;
  std::vector<std::uint8_t> expected(count), actual(count);
  for (std::size_t i = 0; i < count; ++i) expected[i] = std::uint8_t((i * 31U) ^ (i >> 12));
  f.pc.cpu.memory.write_block(0x200000, expected.data(), count);
  f.command(RWGPU_UPLOAD, 0x200000, 0, count);
  f.command(RWGPU_DISPLAY_ACQUIRE, 0, 0, 0);
  f.put(RWGPU_REG_WIDTH, width); f.put(RWGPU_REG_HEIGHT, height);
  const auto iterations = smoke ? 2U : 32U;
  // Acknowledging between frames measures actual dirty-page bookkeeping too.
  auto start = Clock::now();
  for (unsigned i = 0; i < iterations; ++i) {
    const_cast<reverse_windows::C08Scanout*>(f.gpu.active_scanout())->acknowledge();
    f.command(RWGPU_PRESENT_VRAM, 0, 0, count);
  }
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
  check(f.gpu.active_scanout()->read(0, actual.data(), actual.size()) == count, "scanout read failed");
  emit("vram_to_scanout", count, 0, count, iterations, ns, digest(actual), digest(expected));
}
} // namespace

int main(int argc, char** argv) {
  try {
    const bool smoke = argc == 2 && std::string(argv[1]) == "--smoke";
    if (argc > (smoke ? 2 : 1)) throw std::runtime_error("usage: gpu_pipeline_throughput_benchmark [--smoke]");
    for (const auto offset : {0U, 7U}) {
      transfers(smoke, 64U << 10, 64U << 10, offset);
      transfers(smoke, 1U << 20, 1U << 20, offset);
    }
    // 64 MiB distinct requested payload, not a 64 MiB traffic counter over
    // a small ring. Smoke deliberately uses a smaller 2 MiB working set.
    transfers(smoke, (smoke ? 2U : 64U) << 20, 1U << 20, 0);
    present(smoke, 640, 480);
    present(smoke, 1920, 1080);
  } catch (const std::exception& error) {
    std::cerr << "GPU_PIPELINE_FAIL " << error.what() << '\n';
    return 1;
  }
}
