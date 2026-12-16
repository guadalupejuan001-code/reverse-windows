#include "ram_bus.hpp"
#include "vram_bus512.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

// Compile THIS source against either tree using -I, without rewriting includes.
// Alpha predates transfer_payload. Its small adapter below copies only the
// original payload policy (64 bytes: snapshot; otherwise: memmove), deliberately
// removing Stats from BOTH timed candidates. Counters are tested separately in
// transport512_boundary_test, never added to only one side of this measurement.
#ifndef TRANSPORT_BENCH_ALPHA
#define TRANSPORT_BENCH_ALPHA 0
#endif
#ifndef TRANSPORT_SOURCE_ID
#define TRANSPORT_SOURCE_ID "unspecified"
#endif

namespace ram = cosmic_pc::ram_bus;
namespace vram = reverse_windows::vram_bus;

namespace {
#if TRANSPORT_BENCH_ALPHA
constexpr bool ram_refined = false, ram_bulk = false;
constexpr bool vram_refined = false, vram_bulk = false;
#else
constexpr bool ram_refined = ram::kRefined512, ram_bulk = ram::kBulk512;
constexpr bool vram_refined = vram::kRefined512, vram_bulk = vram::kBulk512;
#endif

#if defined(__aarch64__) && defined(__ARM_NEON)
constexpr const char* backend = "aarch64-neon128";
#else
constexpr const char* backend = "portable-cpp-no-neon";
#endif

#if defined(__GNUC__) || defined(__clang__)
#define BENCH_NOINLINE __attribute__((noinline))
inline void observe(std::uint8_t* p, std::size_t n) noexcept {
  // Make each produced range observable to the optimizer without reading it
  // inside the timed loop. The same barrier and call ABI apply to every policy.
  asm volatile("" : : "r"(p), "r"(n) : "memory");
}
#else
#error "This harness requires the GCC/Clang memory barrier used by the ARM64 CI"
#endif

using Copy = void (*)(std::uint8_t*, const std::uint8_t*, const std::uint8_t*, std::size_t);

BENCH_NOINLINE void copy_ram(std::uint8_t* d, const std::uint8_t* s,
                             const std::uint8_t*, std::size_t n) {
  ram::transfer(d, s, n);
}
BENCH_NOINLINE void xor_ram(std::uint8_t* d, const std::uint8_t* s,
                            const std::uint8_t* b, std::size_t n) {
  ram::transfer_with_basis(d, s, b, n);
}
BENCH_NOINLINE void copy_vram(std::uint8_t* d, const std::uint8_t* s,
                              const std::uint8_t*, std::size_t n) {
#if TRANSPORT_BENCH_ALPHA
  if (!n || d == s) return;
  if (n == vram::kBeatBytes) {
    const auto value = vram::detail::load(s);
    vram::detail::store(d, value);
  } else std::memmove(d, s, n);
#else
  vram::transfer_payload(d, s, n, true);
#endif
}
BENCH_NOINLINE void copy_libc(std::uint8_t* d, const std::uint8_t* s,
                              const std::uint8_t*, std::size_t n) {
  std::memmove(d, s, n);
}

struct Options {
  std::uint64_t trial = 0;
  std::size_t slots = 16;
  std::size_t byte_budget = 8 * 1024 * 1024;
};

std::size_t number(const char* value) {
  if (!*value || *value == '-') throw std::runtime_error("expected unsigned integer");
  char* end = nullptr;
  const auto out = std::strtoull(value, &end, 10);
  if (*end || out > std::numeric_limits<std::size_t>::max())
    throw std::runtime_error("invalid unsigned integer");
  return static_cast<std::size_t>(out);
}

Options options(int argc, char** argv) {
  Options result;
  for (int i = 1; i < argc; i += 2) {
    if (i + 1 == argc) throw std::runtime_error("missing option value");
    const std::string key = argv[i];
    const auto value = number(argv[i + 1]);
    if (key == "--trial") result.trial = value;
    else if (key == "--slots") result.slots = value;
    else if (key == "--byte-budget") result.byte_budget = value;
    else throw std::runtime_error("unknown option: " + key);
  }
  if (!result.slots || result.slots > 1024 || (result.slots & (result.slots - 1)))
    throw std::runtime_error("--slots must be a power of two from 1 through 1024");
  if (!result.byte_budget || result.byte_budget > std::size_t{1024} * 1024 * 1024)
    throw std::runtime_error("--byte-budget must be between 1 and 1073741824");
  return result;
}

// Labels describe the branch selected by these runtime sizes and compile flags;
// they are determined outside timing. "shared-libc" must not be interpreted as
// a measurement of a 512-bit mover. NEON128 is four vectors for a 64-byte operand,
// not a hardware 512-bit instruction or a claim about physical RAM channels.
std::string short_path(std::size_t n) {
  if (n == 64) return "snapshot64";
  if (n > 64) return "edges64-all-loaded-before-store";
  if (n == 32) return "snapshot32";
  if (n > 32) return "edges32-all-loaded-before-store";
  if (n >= 16) return "edges16-all-loaded-before-store";
  if (n >= 8) return "edges8-all-loaded-before-store";
  if (n >= 4) return "edges4-all-loaded-before-store";
  if (n >= 2) return "edges2-all-loaded-before-store";
  return "scalar1";
}

std::string ram_path(std::size_t n, bool with_basis) {
  const auto bytes = ram::kBeatBytes;
  if (with_basis) {
    std::string path;
    const auto add = [&](const char* kind, std::size_t width, std::size_t times) {
      if (!times) return;
      if (!path.empty()) path += '+';
      path += kind + std::to_string(width) + "x" + std::to_string(times);
    };
    add("xor", bytes, n / bytes);
    auto left = n % bytes;
    if (bytes == 64 && ram_refined) {
      for (const std::size_t width : {32U, 16U, 8U}) {
        add("xor", width, left / width);
        left %= width;
      }
    }
    add("scalar-xor", 8, left / 8);
    add("scalar-xor", 1, left % 8);
    return path;
  }
  if (bytes == 64 && ram_refined) {
    if (n <= 128) return short_path(n);
    return ram_bulk ? "bulk64-forward+bounded-tail" : "shared-libc-memmove";
  }
  if (n == 32) return "fixed32-exact-operand";
  if (n <= bytes)
    return n == bytes ? "snapshot" + std::to_string(bytes) : "shared-libc-memmove";
  if (n > 128) return "shared-libc-memmove";
  return "chunks" + std::to_string(bytes) + "+libc-tail";
}

std::string vram_path(std::size_t n) {
  if (vram_refined) {
    if (n <= 128) return short_path(n);
    return vram_bulk ? "bulk64-forward+bounded-tail" : "shared-libc-memmove";
  }
  return n == 64 ? "snapshot64" : "shared-libc-memmove";
}

struct AlignedBytes {
  std::vector<std::uint8_t> storage;
  std::uint8_t* data;
  explicit AlignedBytes(std::size_t count) : storage(count + 63) {
    const auto address = reinterpret_cast<std::uintptr_t>(storage.data());
    data = reinterpret_cast<std::uint8_t*>((address + 63) & ~std::uintptr_t{63});
  }
};

void fill(std::uint8_t* data, std::size_t count, std::uint64_t seed) {
  for (std::size_t i = 0; i < count; ++i) {
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    data[i] = static_cast<std::uint8_t>(seed);
  }
}

std::uint64_t checksum(const std::uint8_t* data, std::size_t count) {
  std::uint64_t value = 1469598103934665603ULL;
  for (std::size_t i = 0; i < count; ++i) value = (value ^ data[i]) * 1099511628211ULL;
  return value;
}

void run_case(const Options& opt, const char* operation, Copy copy, bool with_basis,
              std::size_t count, std::size_t offset, const std::string& path) {
  // Ring of contiguous slots, padded to cache-line boundaries. Buffers are
  // disjoint, 64-byte aligned before offset, and each case warms every slot.
  // This measures a hot/reused working set, not cold DRAM bandwidth.
  const auto stride = (count + offset + 63) & ~std::size_t{63};
  const auto bytes = opt.slots * stride;
  AlignedBytes source(bytes), basis(bytes), destination(bytes);
  fill(source.data, bytes, 0x9e3779b97f4a7c15ULL ^ opt.trial);
  fill(basis.data, bytes, 0xd1b54a32d192ed03ULL ^ opt.trial);
  std::memset(destination.data, 0xa6, bytes);
  std::vector<std::uint8_t> expected(bytes, 0xa6);
  for (std::size_t slot = 0; slot < opt.slots; ++slot) {
    const auto start = slot * stride + offset;
    for (std::size_t i = 0; i < count; ++i)
      expected[start + i] = source.data[start + i] ^ (with_basis ? basis.data[start + i] : 0);
    copy(destination.data + start, source.data + start, basis.data + start, count);
    observe(destination.data + start, count);
  }
  if (std::memcmp(destination.data, expected.data(), bytes))
    throw std::runtime_error(std::string(operation) + ": warm-up differs from oracle");

  // Keep tiny copies on the same byte budget too; a fixed iteration cap would
  // otherwise reduce one-byte cases from 32 MiB to only 1 MiB in the native run.
  const auto iterations = std::max<std::size_t>(256, opt.byte_budget / count);
  const auto mask = opt.slots - 1;
  const auto begin = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < iterations; ++i) {
    const auto start = (i & mask) * stride + offset;
    copy(destination.data + start, source.data + start, basis.data + start, count);
    observe(destination.data + start, count);
  }
  const auto elapsed = std::chrono::steady_clock::now() - begin;
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
  if (std::memcmp(destination.data, expected.data(), bytes))
    throw std::runtime_error(std::string(operation) + ": measured output differs from oracle");
  const auto actual_hash = checksum(destination.data, bytes);
  const auto expected_hash = checksum(expected.data(), bytes);
  if (actual_hash != expected_hash) throw std::runtime_error("checksum verification failed");

  std::cout << "{\"schema\":1,\"source\":\"" << TRANSPORT_SOURCE_ID
    << "\",\"headers\":\"" << (TRANSPORT_BENCH_ALPHA ? "alpha" : "candidate")
    << "\",\"backend\":\"" << backend << "\",\"operation\":\"" << operation
    << "\",\"path\":\"" << path << "\",\"accounting\":\"off\",\"cache\":\"warmed-slot-ring\""
    << ",\"trial\":" << opt.trial << ",\"ram_bits\":" << ram::kBeatBytes * 8
    << ",\"ram_refinement\":" << ram_refined << ",\"ram_bulk\":" << ram_bulk
    << ",\"vram_refinement\":" << vram_refined << ",\"vram_bulk\":" << vram_bulk
    << ",\"count\":" << count << ",\"offset\":" << offset
    << ",\"slots\":" << opt.slots << ",\"stride\":" << stride
    << ",\"active_buffers\":" << (with_basis ? 3 : 2)
    << ",\"active_working_set_bytes\":" << bytes * (with_basis ? 3 : 2)
    << ",\"allocated_payload_bytes\":" << bytes * 3
    << ",\"iterations\":" << iterations << ",\"elapsed_ns\":" << ns
    << ",\"ns_per_operation\":" << std::setprecision(10) << double(ns) / iterations
    << ",\"checksum\":\"" << actual_hash << "\",\"expected_checksum\":\"" << expected_hash
    << "\",\"exact\":true}" << '\n';
}
} // namespace

int main(int argc, char** argv) {
  try {
    const auto opt = options(argc, argv);
    constexpr std::size_t counts[] = {
      1, 4, 8, 16, 31, 32, 33, 47, 63, 64, 65, 95, 96, 127, 128,
      129, 255, 256, 257, 4096, 65536
    };
    constexpr std::size_t offsets[] = {0, 7};
    for (const auto count : counts) for (const auto offset : offsets) {
      run_case(opt, "ram-copy", copy_ram, false, count, offset, ram_path(count, false));
      run_case(opt, "ram-xor", xor_ram, true, count, offset, ram_path(count, true));
      run_case(opt, "vram-copy", copy_vram, false, count, offset, vram_path(count));
      run_case(opt, "libc-memmove", copy_libc, false, count, offset, "shared-libc-memmove");
    }
  } catch (const std::exception& error) {
    std::cerr << "TRANSPORT_BENCHMARK_ERROR: " << error.what() << '\n';
    return 1;
  }
}
