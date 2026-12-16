// The same source file is compiled against the previous and candidate trees.
// Verification, poisoning, source changes and fixture setup are outside every
// timed interval. Each completed operation, not only the last one, is checked.
#include "c08_guest_gpu.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
using reverse_windows::GpuVram;
using reverse_windows::GuestGpuC08;
using reverse_windows::QssdDisk;
using cosmic_pc::PcMachine;
using Clock = std::chrono::steady_clock;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
struct Temporary {
  std::filesystem::path path;
  Temporary() {
    auto name = (std::filesystem::temp_directory_path() / "vram-transport-bench-XXXXXX").string();
    check(::mkdtemp(name.data()) != nullptr, "temporary directory"); path = name;
  }
  ~Temporary() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
struct Sum {
  std::uint64_t value = 1469598103934665603ULL;
  void add(const std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { value ^= p[i]; value *= 1099511628211ULL; }
  }
};
void fill(std::vector<std::uint8_t>& p) {
  // SplitMix64 is bijective on 64-bit inputs. Every complete word in this
  // buffer differs, so the 64 MiB case is not a short repeated qSSD block.
  for (std::size_t i = 0; i < p.size(); i += 8) {
    std::uint64_t x = 0x91e10da5c79e7b1dULL + i / 8;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    std::memcpy(p.data() + i, &x, std::min(std::size_t(8), p.size() - i));
  }
}
template<class F> std::uint64_t timed(F&& operation) {
  const auto begin = Clock::now(); operation();
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
}
void exact(const std::uint8_t* p, const std::uint8_t* expected, std::size_t n, Sum& actual, Sum& wanted) {
  check(std::equal(p, p + n, expected), "payload mismatch"); actual.add(p, n); wanted.add(expected, n);
}
void guards(const std::vector<std::uint8_t>& p) {
  check(std::all_of(p.begin(), p.begin() + 16, [](auto b) { return b == 0xa5; }) &&
        std::all_of(p.end() - 16, p.end(), [](auto b) { return b == 0xa5; }), "destination guard changed");
}
std::uint64_t journal_digest(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  check(bool(input), "open journal digest");
  std::array<std::uint8_t,65536> buffer{};
  Sum digest;
  while (input.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || input.gcount())
    digest.add(buffer.data(), std::size_t(input.gcount()));
  check(input.eof(), "journal digest read failed");
  return digest.value;
}
void emit(const char* family, const char* operation, std::size_t count, std::size_t offset,
          std::size_t working, std::size_t iterations, std::uint64_t ns, const Sum& sum,
          const Sum& expected, std::uint64_t commits, std::uint64_t reopen_hash,
          bool stream, bool cold, bool consumer_view, std::uint64_t journal_hash,
          std::uint64_t journal_bytes) {
  check(ns != 0 && sum.value == expected.value, "invalid timing or checksum");
  std::cout << "{\"case_id\":\"" << family << '/' << operation << '/' << count << '/' << offset << '/' << working
      << "\",\"family\":\"" << family << "\",\"operation\":\"" << operation << "\",\"count\":" << count
      << ",\"offset\":" << offset << ",\"working_set_bytes\":" << working
      << ",\"working_set_kind\":\"unique_vram_payload\",\"iterations\":" << iterations
      << ",\"requested_bytes\":" << count * iterations << ",\"elapsed_ns\":" << ns
      << ",\"checksum\":" << sum.value << ",\"expected_checksum\":" << expected.value
      << ",\"exact\":true,\"verified_every_operation\":true,\"poison_outside_timing\":true"
      << ",\"changed_write_sources\":true,\"durable_commits\":" << commits
      << ",\"reopened_logical_checksum\":" << reopen_hash
      << ",\"journal_checksum\":" << journal_hash << ",\"journal_bytes\":" << journal_bytes
      << ",\"stream_exceeds_vram_cache\":" << (stream ? "true" : "false")
      << ",\"cold_vram_cache\":" << (cold ? "true" : "false")
      << ",\"borrowed_view_consumer\":" << (consumer_view ? "true" : "false") << "}\n";
}
std::uint64_t reopen(const std::filesystem::path& path, std::uint64_t base,
                     const std::vector<std::uint8_t>& payload, std::size_t offset,
                     std::size_t working, std::size_t count, std::uint64_t commits) {
  QssdDisk disk(path, QssdDisk::Access::ReadOnly);
  check(disk.stats().commits == commits, "durable commit count changed after reopen");
  std::vector<std::uint8_t> output(count + 32, 0xa5); Sum actual, expected;
  for (std::size_t at = 0; at < working; at += count) {
    std::fill(output.begin(), output.end(), 0xa5);
    check(disk.read_bytes(base + offset + at, output.data() + 16, count), "reopen read failed");
    guards(output); exact(output.data() + 16, payload.data() + offset + at, count, actual, expected);
  }
  return actual.value;
}
void direct_case(bool smoke, std::size_t count, std::size_t offset, std::size_t working) {
  Temporary tmp; const auto path = tmp.path / "direct.rqvd";
  const auto slots = working / count;
  check(slots && working == slots * count, "bad working set");
  const auto iterations = slots * (slots == 1 ? (smoke ? 2U : 16U) : 1U);
  const bool stream = working > GpuVram::kResidentBytes;
  constexpr std::uint64_t address = 0x100000000ULL;
  std::vector<std::uint8_t> payload(working + offset), output(count + 32, 0xa5);
  fill(payload); std::uint64_t write_ns = 0, read_ns = 0, cold_ns = 0, commits = 0;
  Sum written, expected_write, read, expected_read, cold_read, expected_cold;
  {
    GpuVram vram(path);
    check(vram.power_on(), "power on failed");
    for (std::size_t i = 0; i < iterations; ++i) {
      const auto at = (i % slots) * count + offset;
      if (i >= slots) for (std::size_t j = 0; j < count; ++j) payload[at + j] ^= 0xa7;
      write_ns += timed([&] {
        check(vram.write(address + at, payload.data() + at, count) == GpuVram::Result::Complete, "direct write");
      });
      std::fill(output.begin(), output.end(), 0xa5);
      check(vram.read(address + at, output.data() + 16, count) == GpuVram::Result::Complete, "verify direct write");
      guards(output); exact(output.data() + 16, payload.data() + at, count, written, expected_write);
    }
    for (std::size_t i = 0; i < iterations; ++i) {
      const auto at = (i % slots) * count + offset;
      std::fill(output.begin(), output.end(), 0xa5);
      read_ns += timed([&] {
        check(vram.read(address + at, output.data() + 16, count) == GpuVram::Result::Complete, "direct read");
      });
      guards(output); exact(output.data() + 16, payload.data() + at, count, read, expected_read);
    }
    // This distinct control intentionally includes allocation/refill after
    // resetting only VRAM's cache outside timing. It is not a cold-DRAM claim.
    vram.reset();
    for (std::size_t i = 0; i < slots; ++i) {
      const auto at = i * count + offset;
      std::fill(output.begin(), output.end(), 0xa5);
      cold_ns += timed([&] {
        check(vram.read(address + at, output.data() + 16, count) == GpuVram::Result::Complete, "cold direct read");
      });
      guards(output); exact(output.data() + 16, payload.data() + at, count, cold_read, expected_cold);
    }
    commits = vram.commits(); check(commits == iterations, "write request stopped committing");
  }
  const auto hash = reopen(path, address, payload, offset, working, count, commits);
  const auto disk_hash = journal_digest(path), disk_bytes = std::filesystem::file_size(path);
  emit("direct", "write", count, offset, working, iterations, write_ns, written, expected_write, commits, hash, stream, false, false, disk_hash, disk_bytes);
  emit("direct", "read", count, offset, working, iterations, read_ns, read, expected_read, commits, hash, stream, stream, false, disk_hash, disk_bytes);
  emit("direct", "read_cold", count, offset, working, slots, cold_ns, cold_read, expected_cold, commits, hash, stream, true, false, disk_hash, disk_bytes);
}
struct Device {
  PcMachine pc{PcMachine::high_ram_address_space(64ULL << 30, true), 192U << 20};
  GuestGpuC08 gpu;
  explicit Device(const std::filesystem::path& path) : gpu(pc, path) { gpu.reset(); gpu.config_write(4, 2, 6); }
  void put(unsigned r, unsigned v) { check(gpu.write32(RWGPU_BAR_DEFAULT + r, v), "MMIO write"); }
  void command(unsigned op, std::uint64_t source, std::uint64_t target, std::size_t count) {
    put(RWGPU_REG_OFFSET_LO, unsigned(source)); put(RWGPU_REG_OFFSET_HI, unsigned(source >> 32));
    put(RWGPU_REG_AUX_LO, unsigned(target)); put(RWGPU_REG_AUX_HI, unsigned(target >> 32));
    put(RWGPU_REG_LENGTH, unsigned(count)); put(RWGPU_REG_LENGTH_HI, 0);
    auto ticket = gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_COMPLETED) + 1; if (!ticket) ++ticket;
    put(RWGPU_REG_TICKET, ticket); put(RWGPU_REG_DOORBELL, op);
    check(gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_COMPLETED) == ticket &&
          gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_STATUS) == RWGPU_OK, "public transfer failed");
  }
};
void public_case(bool smoke, std::size_t count, std::size_t offset, std::size_t working) {
  Temporary tmp; const auto path = tmp.path / "public.rqvd";
  const auto slots = working / count;
  const auto iterations = slots * (slots == 1 ? (smoke ? 2U : 16U) : 1U);
  constexpr std::uint64_t address = 0x100000000ULL, source = 0x200000, target = 0x8000000, verify = 0x20000000;
  std::vector<std::uint8_t> payload(working + offset), output(count + 32, 0xa5), poison(count + 32, 0xa5);
  fill(payload); std::uint64_t upload_ns = 0, download_ns = 0, cold_ns = 0;
  Sum uploaded, expected_upload, downloaded, expected_download, cold_read, expected_cold;
  {
    Device d(path);
    d.pc.cpu.memory.write_block(source, payload.data(), payload.size());
    for (std::size_t i = 0; i < iterations; ++i) {
      const auto at = (i % slots) * count + offset;
      if (i >= slots) {
        for (std::size_t j = 0; j < count; ++j) payload[at + j] ^= 0xa7;
        d.pc.cpu.memory.write_block(source + at, payload.data() + at, count);
      }
      upload_ns += timed([&] { d.command(RWGPU_UPLOAD, source + at, address + at, count); });
      d.pc.cpu.memory.write_block(verify - 16, poison.data(), poison.size());
      d.command(RWGPU_DOWNLOAD, address + at, verify, count);
      d.pc.cpu.memory.read_block(verify - 16, output.data(), output.size());
      guards(output); exact(output.data() + 16, payload.data() + at, count, uploaded, expected_upload);
    }
    for (std::size_t i = 0; i < iterations; ++i) {
      const auto at = (i % slots) * count + offset;
      d.pc.cpu.memory.write_block(target + at - 16, poison.data(), poison.size());
      download_ns += timed([&] { d.command(RWGPU_DOWNLOAD, address + at, target + at, count); });
      d.pc.cpu.memory.read_block(target + at - 16, output.data(), output.size());
      guards(output); exact(output.data() + 16, payload.data() + at, count, downloaded, expected_download);
    }
    d.gpu.set_vram_cache_enabled(false); d.gpu.set_vram_cache_enabled(true);
    for (std::size_t i = 0; i < slots; ++i) {
      const auto at = i * count + offset;
      d.pc.cpu.memory.write_block(target + at - 16, poison.data(), poison.size());
      cold_ns += timed([&] { d.command(RWGPU_DOWNLOAD, address + at, target + at, count); });
      d.pc.cpu.memory.read_block(target + at - 16, output.data(), output.size());
      guards(output); exact(output.data() + 16, payload.data() + at, count, cold_read, expected_cold);
    }
  }
  const auto hash = reopen(path, address, payload, offset, working, count, iterations);
  const auto disk_hash = journal_digest(path), disk_bytes = std::filesystem::file_size(path);
  const bool stream = working > GpuVram::kResidentBytes;
  emit("c08", "ram_to_vram", count, offset, working, iterations, upload_ns, uploaded, expected_upload, iterations, hash, stream, false, false, disk_hash, disk_bytes);
  emit("c08", "vram_to_ram", count, offset, working, iterations, download_ns, downloaded, expected_download, iterations, hash, stream, stream, false, disk_hash, disk_bytes);
  emit("c08", "vram_to_ram_cold", count, offset, working, slots, cold_ns, cold_read, expected_cold, iterations, hash, stream, true, false, disk_hash, disk_bytes);
}
}
int main(int argc, char** argv) {
  try {
    bool smoke = false; std::string suite = "all";
    for (int i = 1; i < argc; ++i) {
      const std::string a = argv[i];
      if (a == "--smoke") smoke = true;
      else if (a == "--suite" && i + 1 < argc) suite = argv[++i];
      else throw std::runtime_error("usage: vram_transport_benchmark [--smoke] [--suite direct|c08|all]");
    }
    check(suite == "all" || suite == "direct" || suite == "c08", "unknown suite");
    const auto run = [&](std::size_t count, std::size_t offset, std::size_t working) {
      if (suite != "c08") direct_case(smoke, count, offset, working);
      if (suite != "direct") public_case(smoke, count, offset, working);
    };
    for (const auto count : {1U,8U,32U,33U,47U,63U,64U,4096U,1U << 20}) {
      run(count, 0, count); run(count, 7, count);
    }
    run(1U << 20, 0, (smoke ? 2U : 64U) << 20);
  } catch (const std::exception& e) {
    std::cerr << "VRAM_TRANSPORT_BENCHMARK_FAIL " << e.what() << '\n'; return 1;
  }
}
