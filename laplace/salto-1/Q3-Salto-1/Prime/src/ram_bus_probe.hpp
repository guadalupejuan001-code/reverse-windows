#pragma once

#include "bus_caudal_probe.hpp"
#include "memory_fabric.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <string>

namespace reverse_windows {

enum class RamRuleMode { Packed = 0, Seeded = 1 };

inline constexpr bool kRamReadSpansEnabled = MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS != 0;
inline constexpr std::size_t kRamReadSpansMaxBytes = cosmic_pc::EtherStateRam::kReadSpanMaxBytes;
inline constexpr std::uint64_t kRamSeedZeroPrefixBytes = 1ULL << 20;

inline std::string ram_seed_hex(std::uint64_t seed) {
  constexpr char digits[] = "0123456789abcdef";
  std::string text(18, '0');
  text[1] = 'x';
  for (std::size_t digit = 0; digit < 16; ++digit)
    text[2 + digit] = digits[(seed >> (4 * (15 - digit))) & 15];
  return text;
}

// This describes a backend that can supply eligible rules, not a count of
// executed reads. Packed QRAM has a zero background and cannot be seeded.
inline bool ram_read_spans_session_eligible(const cosmic_pc::MemoryFabric& memory) noexcept {
  return kRamReadSpansEnabled && memory.seeded_field() && !memory.qram_packed();
}

// Append the same native configuration to the full and compact RAM profiles.
inline void write_ram_transport_fields(std::ostream& out, const cosmic_pc::MemoryFabric& memory) {
  out << ",\"ram_rule_mode\":\""
      << (memory.seeded_field() ? "seeded" : memory.qram_packed() ? "packed" : "legacy") << '"'
      << ",\"ram_seed_hex\":";
  if (memory.seeded_field()) out << '"' << ram_seed_hex(memory.field_seed()) << '"';
  else out << "null";
  out << ",\"ram_bus_width_bits\":" << cosmic_pc::MemoryFabric::kRamBusBits
      << ",\"ram_bus_transfer_bytes\":" << cosmic_pc::MemoryFabric::kRamBusBytes
      << ",\"ram_read32_enabled\":" << (cosmic_pc::MemoryFabric::kUsesStateRam ? "true" : "false")
      << ",\"ram_read32_scope\":\"aligned-compact-rules\""
      << ",\"ram_read_spans_enabled\":" << (kRamReadSpansEnabled ? "true" : "false")
      << ",\"ram_read_spans_scope\":\"generated-rules\""
      << ",\"ram_read_spans_max_bytes\":" << kRamReadSpansMaxBytes
      << ",\"ram_read_spans_session_eligible\":"
      << (ram_read_spans_session_eligible(memory) ? "true" : "false")
      << ",\"ram_bus512_refinement\":" << (cosmic_pc::ram_bus::kRefined512 ? "true" : "false")
      << ",\"ram_bus512_bulk\":" << (cosmic_pc::ram_bus::kBulk512 ? "true" : "false");
  // Present once a session has measured it; writing a profile never measures.
  if (const auto* caudal = bus_caudal::measured()) {
    out << ",\"ram_bus_caudal\":";
    caudal->write_json(out);
  }
}

struct RamBusProbeResult {
  bool passed = false;
  bool packed_read32 = false;
  std::optional<bool> generated_reads;
  bool no_backing = false;
  bool reads_preserved_state = false;
  std::uint64_t logical_bytes = 0;
  std::uint64_t spilled_pages = 0, backing_reads = 0, backing_writes = 0;
  unsigned packed_read32_cases = 0, generated_read_cases = 0;

  void write_json(std::ostream& out) const {
    out << "{\"passed\":" << (passed ? "true" : "false")
        << ",\"isolated\":true,\"scope\":\"isolated-memory-fabric\""
        << ",\"ram_bus_width_bits\":" << cosmic_pc::MemoryFabric::kRamBusBits
        << ",\"ram_bus_transfer_bytes\":" << cosmic_pc::MemoryFabric::kRamBusBytes
        << ",\"ram_read_spans_enabled\":" << (kRamReadSpansEnabled ? "true" : "false")
        << ",\"packed_read32\":" << (packed_read32 ? "true" : "false")
        << ",\"generated_reads\":";
    if (generated_reads) out << (*generated_reads ? "true" : "false");
    else out << "null";
    out << ",\"logical_bytes\":" << logical_bytes
        << ",\"no_backing\":" << (no_backing ? "true" : "false")
        << ",\"spilled_pages\":" << spilled_pages
        << ",\"backing_reads\":" << backing_reads
        << ",\"backing_writes\":" << backing_writes
        << ",\"reads_preserved_state\":" << (reads_preserved_state ? "true" : "false")
        << ",\"packed_read32_cases\":" << packed_read32_cases
        << ",\"generated_read_cases\":" << generated_read_cases << '}';
  }
};

// Run only as part of an explicit hardware check or self-test. These fresh,
// bounded fabrics never attach a disk, backing store, media or guest session.
// A successful generated-rule probe does not imply use in the packed guest.
inline RamBusProbeResult run_ram_bus_probe() {
  using Memory = cosmic_pc::MemoryFabric;
  constexpr std::uint64_t logical_bytes = 64ULL << 30;
  constexpr auto page = Memory::kPageSize;
  RamBusProbeResult result;
  result.logical_bytes = logical_bytes;
  result.no_backing = true;
  result.reads_preserved_state = true;

  const auto record_state = [&](const Memory& memory, const Memory::Metrics& before) {
    const auto after = memory.metrics();
    result.no_backing = result.no_backing && !memory.has_page_backing();
    result.spilled_pages += after.spilled_pages;
    result.backing_reads += after.backing_reads;
    result.backing_writes += after.backing_writes;
    result.reads_preserved_state = result.reads_preserved_state &&
        before.logical_bytes == logical_bytes && after.logical_bytes == logical_bytes &&
        before.allocated_bytes == after.allocated_bytes && before.metadata_bytes == after.metadata_bytes &&
        before.allocated_pages == after.allocated_pages && before.page_state_vectors == after.page_state_vectors &&
        before.pattern_delta_pages == after.pattern_delta_pages;
  };
  const auto read = [](Memory& memory, std::uint64_t address, std::uint8_t* output,
                       std::size_t count, bool exclusive) {
    if (exclusive) {
      const Memory::ExclusiveRamReads ownership(memory);
      memory.read_block(address, output, count);
    } else {
      memory.read_block(address, output, count);
    }
  };

  {
    Memory packed(logical_bytes, 16 * page);
    packed.configure_qram_packed();
    constexpr auto base = logical_bytes - 64;
    std::array<std::uint8_t, 64> expected{};
    constexpr std::array<std::size_t, 8> changed{{0, 9, 18, 31, 32, 45, 55, 63}};
    for (std::size_t i = 0; i < changed.size(); ++i) {
      expected[changed[i]] = static_cast<std::uint8_t>(0x31 + 17 * i);
      packed.write_byte(base + changed[i], expected[changed[i]]);
    }
    const auto before = packed.metrics();
    result.packed_read32 = packed.qram_packed() && !packed.seeded_field() &&
        before.allocated_pages == 0 && before.pattern_delta_pages == 1 && packed.read_byte(0) == 0 &&
        packed.read_byte(base & 0xffffffffULL) == 0;
    for (const bool exclusive : {false, true}) {
      for (const std::size_t offset : {std::size_t{0}, std::size_t{32}}) {
        std::array<std::uint8_t, 34> actual;
        actual.fill(0xa5);
        read(packed, base + offset, actual.data() + 1, 32, exclusive);
        ++result.packed_read32_cases;
        result.packed_read32 = result.packed_read32 && actual.front() == 0xa5 && actual.back() == 0xa5;
        for (std::size_t byte = 0; byte < 32; ++byte)
          result.packed_read32 = result.packed_read32 && actual[byte + 1] == expected[offset + byte];
      }
    }
    record_state(packed, before);
  }

  if constexpr (kRamReadSpansEnabled) {
    Memory generated(logical_bytes, 16 * page);
    constexpr std::uint64_t seed = 0x7153a9c4e2b860dfULL;
    constexpr auto base = logical_bytes - 2 * page;
    generated.configure_seeded_field(seed, kRamSeedZeroPrefixBytes, true);
    // Independent byte oracle for the documented SplitMix64 coordinate field.
    const auto original_byte = [](std::uint64_t address) {
      auto value = seed + (address / 8 + 1) * 0x9e3779b97f4a7c15ULL;
      value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
      value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
      value ^= value >> 31;
      return static_cast<std::uint8_t>(value >> (8 * (address % 8)));
    };
    struct Change { std::uint64_t offset; std::uint8_t mask; };
    constexpr std::array<Change, 6> changes{{{5, 0x31}, {39, 0x53}, {127, 0x75},
                                           {253, 0x97}, {page - 7, 0xb9}, {page + 2, 0xdb}}};
    const auto expected_byte = [&](std::uint64_t address) {
      auto value = original_byte(address);
      for (const auto& change : changes)
        if (address == base + change.offset) value ^= change.mask;
      return value;
    };
    for (const auto& change : changes)
      generated.write_byte(base + change.offset, expected_byte(base + change.offset));
    const auto before = generated.metrics();
    bool correct = generated.seeded_field() && !generated.qram_packed() &&
        before.allocated_pages == 0 && before.pattern_delta_pages == 2;
    struct Range { std::size_t offset, count; };
    // None selects the aligned read32 or one-word path. The last read also
    // exercises the page split, with a generated compact rule on each side.
    constexpr std::array<Range, 6> ranges{{{1, 17}, {7, 63}, {9, 127},
                                          {0, 256}, {37, 32}, {page - 15, 31}}};
    for (const bool exclusive : {false, true}) {
      for (const auto& range : ranges) {
        std::array<std::uint8_t, kRamReadSpansMaxBytes + 2> actual;
        actual.fill(0xa5);
        read(generated, base + range.offset, actual.data() + 1, range.count, exclusive);
        ++result.generated_read_cases;
        correct = correct && actual.front() == 0xa5 && actual[range.count + 1] == 0xa5;
        for (std::size_t byte = 0; byte < range.count; ++byte)
          correct = correct && actual[byte + 1] == expected_byte(base + range.offset + byte);
      }
    }
    result.generated_reads = correct;
    record_state(generated, before);
  }
  result.passed = result.packed_read32 && (!kRamReadSpansEnabled || result.generated_reads.value_or(false)) &&
      result.no_backing && result.spilled_pages == 0 && result.backing_reads == 0 && result.backing_writes == 0 &&
      result.reads_preserved_state;
  return result;
}

}  // namespace reverse_windows
