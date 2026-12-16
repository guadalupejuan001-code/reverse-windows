#include "memory_fabric.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {
using Memory = cosmic_pc::MemoryFabric;
using Clock = std::chrono::steady_clock;
constexpr std::size_t page = Memory::kPageSize;
constexpr std::uint64_t seed = UINT64_C(0xb715a3d459e6f821);
constexpr std::uint64_t base = 4 * page;
unsigned checks = 0;
void need(bool ok, const char* why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}
std::uint64_t mix(std::uint64_t x) {
  x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
  return x ^ (x >> 31);
}
std::uint8_t seeded_byte(std::uint64_t address) {
  return static_cast<std::uint8_t>(mix(seed + (address / 8 + 1) *
      UINT64_C(0x9e3779b97f4a7c15)) >> ((address % 8) * 8));
}
std::vector<std::uint8_t> random_bytes(std::size_t bytes) {
  std::vector<std::uint8_t> result(bytes);
  for (std::size_t i = 0; i < bytes; i += 8) {
    const auto value = mix(UINT64_C(0x4617ab48352ca69e) + i);
    for (std::size_t j = 0; j < std::min(std::size_t{8}, bytes - i); ++j)
      result[i + j] = static_cast<std::uint8_t>(value >> (8 * j));
  }
  return result;
}
void coordinate_bounds() {
  constexpr std::array<std::size_t, 31> sizes{{0,1,2,3,4,7,8,9,15,16,17,31,32,33,
      63,64,65,127,128,129,255,256,257,511,512,513,1023,2048,4095,4096,8193}};
  for (const mundo_x::EtherCoordinateRule rule : {
      mundo_x::EtherCoordinateRule{seed, 0}, {seed, UINT64_MAX - 32},
      {UINT64_C(0x5a1937e25fc38b71)}, {UINT64_C(0x5353535353535353)}}) {
    for (std::size_t offset = 0; offset < 64; ++offset) for (const auto count : sizes) {
      std::vector<std::uint8_t> actual(count + 18, 0xa7);
      rule.read(offset, actual.data() + 9, count);
      for (std::size_t i = 0; i < count; ++i)
        need(actual[9 + i] == rule.byte(offset + i), "coordinate burst differs from scalar rule");
      need(std::all_of(actual.begin(), actual.begin() + 9, [](auto v) { return v == 0xa7; }) &&
          std::all_of(actual.end() - 9, actual.end(), [](auto v) { return v == 0xa7; }),
          "coordinate burst wrote beyond count");
    }
  }
#if defined(__unix__) || defined(__APPLE__)
  const auto host_page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  auto* mapping = static_cast<std::uint8_t*>(mmap(nullptr, 3 * host_page,
      PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  need(mapping != MAP_FAILED, "guard mapping failed");
  need(mprotect(mapping + host_page, host_page, PROT_READ | PROT_WRITE) == 0,
      "guard page protection failed");
  const mundo_x::EtherCoordinateRule rule{seed, 37};
  for (const auto count : sizes) if (count && count <= host_page) {
    rule.read(3, mapping + 2 * host_page - count, count);
    need(mapping[2 * host_page - 1] == rule.byte(count + 2), "guarded tail differs");
    rule.read(7, mapping + host_page, count);
    need(mapping[host_page] == rule.byte(7), "guarded head differs");
  }
  munmap(mapping, 3 * host_page);
#endif
}
void dense_reuse_contract() {
  for (bool field : {false, true}) {
    Memory memory(64ULL << 30, 32 * page);
    memory.configure_seeded_field(seed, 0, field);
    auto first = random_bytes(4 * page);
    auto second = first;
    for (auto& b : second) b ^= 0x69;
    memory.write_block(base, first.data(), first.size());
    const auto pages = memory.allocated_pages();
    need(pages == 4, "dense fixture unexpectedly compressed");
    const auto before = memory.resident_read_view(base, page).bytes;
    memory.write_block(base, second.data(), second.size());
    std::vector<std::uint8_t> actual(first.size());
    memory.read_block(base, actual.data(), actual.size());
    need(actual == second && memory.allocated_pages() == pages, "dense overwrite changed data or page count");
#if defined(MUNDO_X_ETHER_DENSE_WRITE_REUSE) && MUNDO_X_ETHER_DENSE_WRITE_REUSE
    if (field) need(memory.resident_read_view(base, page).bytes == before,
        "unique disjoint dense store failed to reuse its page");
#else
    (void)before;
#endif
    // Borrowed packed bytes may be source values, including coefficient mode.
    // Reuse must not destroy them before the whole store has been captured.
    const auto view = memory.resident_read_view(base, page);
    std::vector<std::uint8_t> captured(view.bytes, view.bytes + page);
    memory.write_block(base, view.bytes, page);
    memory.read_block(base, actual.data(), page);
    need(std::equal(captured.begin(), captured.end(), actual.begin()), "aliased dense source lost snapshot semantics");

    need(memory.try_copy_to_implicit_page(base, base + 5 * page), "COW fixture did not share");
    memory.write_block(base, first.data(), page);
    memory.read_block(base + 5 * page, actual.data(), page);
    need(std::equal(captured.begin(), captured.end(), actual.begin()), "dense overwrite corrupted COW peer");
    memory.read_block(base, actual.data(), page);
    need(std::equal(first.begin(), first.begin() + page, actual.begin()), "COW writer has wrong bytes");

    // Borrowed sources on either side of a crossing destination retain the
    // fallback's bounded memmove semantics; they must not enter dense reuse.
    for (std::size_t source_page : {std::size_t{0}, std::size_t{1}}) {
      memory.write_block(base, first.data(), first.size());
      const auto source_view = memory.resident_read_view(base + source_page * page, 64);
      std::array<std::uint8_t, 64> source_copy;
      std::copy_n(source_view.bytes, source_copy.size(), source_copy.data());
      memory.write_block(base + page - 16, source_view.bytes, source_copy.size());
      memory.read_block(base + page - 16, actual.data(), source_copy.size());
      need(std::equal(source_copy.begin(), source_copy.end(), actual.begin()),
          "borrowed cross-page store corrupted its captured source");
    }
    // Exercise the exact crossing-store cutoff and the first fallback size.
    // Comparing the whole fixture also checks bytes outside the write range.
    for (std::size_t count : {page, page + 1}) {
      memory.write_block(base, first.data(), first.size());
      auto wanted = first;
      std::copy_n(second.data(), count, wanted.data() + 7);
      memory.write_block(base + 7, second.data(), count);
      memory.read_block(base, actual.data(), actual.size());
      need(actual == wanted, "cross-page write cutoff changed data or neighbors");
    }
    // An undo request must capture the complete old range before mutation.
    std::vector<std::uint8_t> previous(3 * page + 17), expected(previous.size());
    memory.read_block(base + 7, expected.data(), expected.size());
    memory.write_ram_block_with_previous(base + 7, second.data(), previous.data(), previous.size());
    need(previous == expected, "bulk undo operand was not captured exactly");
    memory.read_block(base + 7, actual.data(), previous.size());
    need(std::equal(second.begin(), second.begin() + previous.size(), actual.begin()), "unaligned dense write differs");
    const auto m = memory.metrics();
    need(!m.backing_reads && !m.backing_writes && !m.spilled_pages, "dense overwrite unexpectedly used backing");
  }
}
struct Fixture {
  std::string storage;
  std::size_t extent;
  Memory memory;
  std::vector<std::uint8_t> expected, alternate, output;
  Fixture(std::string kind, std::size_t bytes)
      : storage(std::move(kind)), extent(bytes), memory(64ULL << 30, 2 * bytes + (1ULL << 20)),
        expected(bytes + 8), alternate(bytes + 8), output(bytes + 8, 0xcc) {
    const bool dense = storage.rfind("dense", 0) == 0;
    if (storage == "dense_packed") memory.configure_qram_packed();
    else memory.configure_seeded_field(seed, 0, true);
    if (dense) {
      expected = random_bytes(bytes + 8);
      memory.write_block(base, expected.data(), expected.size());
      need(memory.allocated_pages() >= bytes / page, "benchmark dense fixture not resident");
    } else {
      for (std::size_t i = 0; i < expected.size(); ++i) expected[i] = seeded_byte(base + i);
      if (storage == "compact_patched") {
        for (std::size_t i = 0; i < bytes; i += page) {
          for (auto at : {0U, 33U, 127U, 2047U, 4095U}) if (i + at < expected.size()) {
            expected[i + at] ^= 0xad;
            memory.write_byte(base + i + at, expected[i + at]);
          }
        }
      }
      need(!memory.allocated_pages(), "benchmark compact fixture materialized pages");
    }
    alternate = expected;
    for (auto& b : alternate) b ^= 0x5b;
  }
};
std::uint64_t digest(const std::uint8_t* bytes, std::size_t count, std::uint64_t value) {
  for (std::size_t i = 0; i < count; ++i) value = (value ^ bytes[i]) * UINT64_C(1099511628211);
  return value;
}
void measure(Fixture& f, const std::string& operation, std::size_t count, std::size_t offset, bool smoke) {
  if (count > f.extent) return;
  const bool compact_write = operation == "write" && f.storage == "compact_patched";
  const auto stride = compact_write ? page : count;
  const auto slots = f.extent / stride;
  const auto calls = std::min(slots, smoke ? std::size_t{2048} : std::size_t{65536});
  const auto step = std::max(std::size_t{1}, slots / calls);
  // Small compact writes rotate between two exact values at a bounded number
  // of words per page. They remain compact instead of covertly becoming a
  // dense-write benchmark. An odd pass count leaves alternate as the oracle.
  const auto passes = compact_write && calls < 4096 ? (4096 / calls) * 2 + 1 : 1;
  std::vector<std::size_t> positions(calls);
  for (std::size_t i = 0; i < calls; ++i)
    positions[i] = i * step * stride + offset + (compact_write ? 512 : 0);
  // Passes and unique locations are explicitly counted independently.
  // For small operands this samples the stated address span rather than
  // pretending to read all64MiB. Output and RAM reside over that whole span.
  const auto before = f.memory.allocated_pages();
  const auto retained = f.memory.allocated_bytes();
  const auto source_buffers = operation == "write"
      ? f.alternate.size() + (passes > 1 ? f.expected.size() : 0) : 0;
  const auto poison_requested_output = [&] {
    // Every requested byte must be replaced by this case's actual reader.
    // A previous case's correct output cannot hide a skipped/partial read.
    for (auto pos : positions)
      for (std::size_t i = 0; i < count; ++i)
        f.output[pos + i] = f.expected[pos + i] ^ 0xa5;
  };
  if (operation == "read") poison_requested_output();
  const auto started = Clock::now();
  if (operation == "read") {
    for (auto pos : positions) f.memory.read_block(base + pos, f.output.data() + pos, count);
  } else {
    for (std::size_t pass = 0; pass < passes; ++pass) {
      const auto* source = pass % 2 ? f.expected.data() : f.alternate.data();
      for (auto pos : positions) f.memory.write_block(base + pos, source + pos, count);
    }
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
  if (operation == "write") {
    for (auto pos : positions) std::memcpy(f.expected.data() + pos, f.alternate.data() + pos, count);
    poison_requested_output(); // Verification reads also cannot reuse stale output.
    for (auto pos : positions) f.memory.read_block(base + pos, f.output.data() + pos, count);
  }
  std::uint64_t actual_hash = UINT64_C(1469598103934665603), expected_hash = actual_hash;
  bool exact = true;
  for (auto pos : positions) {
    exact &= std::memcmp(f.output.data() + pos, f.expected.data() + pos, count) == 0;
    actual_hash = digest(f.output.data() + pos, count, actual_hash);
    expected_hash = digest(f.expected.data() + pos, count, expected_hash);
  }
  const auto metrics = f.memory.metrics();
  need(exact && actual_hash == expected_hash, "throughput oracle mismatch");
  need(operation != "read" || before == f.memory.allocated_pages(), "read materialized RAM");
  need(!compact_write || !f.memory.allocated_pages(), "compact write became dense");
  need(!metrics.backing_reads && !metrics.backing_writes && !metrics.spilled_pages, "benchmark unexpectedly spilled");
  std::cout << "{\"family\":\"qram\",\"case_id\":\"" << f.storage << '/' << operation << '/' << count
      << '/' << offset << '/' << f.extent << "\",\"operation\":\"" << operation << "\",\"storage\":\"" << f.storage
      << "\",\"count\":" << count << ",\"offset\":" << offset << ",\"logical_span_bytes\":" << f.extent
      << ",\"fixture_payload_bytes\":" << retained + f.output.size() + source_buffers
      << ",\"working_set_kind\":\"allocated_fixture_payload\",\"unique_requested_bytes\":" << count * calls
      << ",\"retained_ram_bytes\":" << retained << ",\"iterations\":" << calls * passes << ",\"requested_bytes\":" << count * calls * passes
      << ",\"elapsed_ns\":" << elapsed << ",\"checksum\":\"" << actual_hash << "\",\"expected_checksum\":\"" << expected_hash
      << "\",\"exact\":true,\"materialized_pages_before\":" << before << ",\"materialized_pages_after\":" << f.memory.allocated_pages()
      << ",\"backing_reads\":" << metrics.backing_reads << ",\"backing_writes\":" << metrics.backing_writes
      << ",\"pass_count\":" << passes << ",\"source_buffers_bytes\":" << source_buffers
      << ",\"destination_buffer_bytes\":" << f.output.size() << "}\n";
  // Make subsequent writes real mutations without reallocating or using a
  // cached answer. Reads later in the matrix compare against current bytes.
  if (operation == "write") for (auto pos : positions)
    for (std::size_t i = 0; i < count; ++i) f.alternate[pos + i] = f.expected[pos + i] ^ 0x5b;
}
void benchmark(bool smoke) {
  for (const auto extent : {std::size_t{64} << 10, (smoke ? std::size_t{2} : std::size_t{64}) << 20}) {
    for (const auto* storage : {"compact_seed", "compact_patched", "dense_packed", "dense_seeded"}) {
      Fixture f(storage, extent);
      for (const auto count : {std::size_t{1}, std::size_t{8}, std::size_t{32}, std::size_t{64}, std::size_t{4096}, std::size_t{1048576}})
        for (const auto offset : {std::size_t{0}, std::size_t{7}}) {
          measure(f, "read", count, offset, smoke);
          if (f.storage.rfind("dense", 0) == 0 || (f.storage == "compact_patched" && count <= 64))
            measure(f, "write", count, offset, smoke);
        }
    }
  }
}
} // namespace
int main(int argc, char** argv) {
  try {
    bool bench = false, smoke = false;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--benchmark") bench = true;
      else if (arg == "--smoke") smoke = true;
      else throw std::runtime_error("unknown argument");
    }
    if (bench) benchmark(smoke);
    else {
      coordinate_bounds();
      dense_reuse_contract();
      std::cout << "PASS ether throughput contracts checks=" << checks << '\n';
    }
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL ether throughput: " << e.what() << '\n';
    return 1;
  }
}
