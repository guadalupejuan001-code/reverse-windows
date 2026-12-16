#include "memory_fabric.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {
using Ram = cosmic_pc::EtherStateRam;
using Memory = cosmic_pc::MemoryFabric;
using Resolution = Ram::ReadResolution;
constexpr std::size_t page = Memory::kPageSize;
constexpr std::uint64_t base = 2 * page;
using Page = std::array<std::uint8_t, page>;
unsigned checks = 0;
void require(bool ok, const char* why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}
auto state(const Memory& memory) {
  const auto m = memory.metrics();
  return std::make_tuple(m.allocated_pages, m.allocated_bytes, m.pattern_delta_pages,
      m.pattern_delta_bytes, m.spilled_pages, m.backing_reads, m.backing_writes,
      memory.connector_payload_bytes(), memory.media_reference_pages(),
      memory.page_table_epoch());
}
Page random_page(unsigned seed) {
  std::mt19937 generator(seed);
  Page result;
  for (auto& byte : result) byte = static_cast<std::uint8_t>(generator());
  return result;
}
Page scalar_page(const Memory& memory, std::uint64_t address) {
  Page result;
  for (unsigned i = 0; i < page; ++i) result[i] = memory.read_byte(address + i);
  return result;
}
void resolve_equals(Memory& memory, std::uint64_t address, unsigned count,
                    Resolution expected_kind, const Page& oracle, unsigned inside) {
  std::array<std::uint8_t, page + 2> value;
  value.fill(0xa7);
  Memory::ResidentReadView view;
  const auto before = state(memory);
  const auto result = memory.try_read_view_or_value(address, value.data() + 1, count, view);
  require(result == expected_kind, "unexpected representation resolution");
  require(state(memory) == before, "resolution changed RAM representation or backing state");
  if (result == Resolution::ResidentView) {
    require(view.bytes != nullptr, "dense resolution omitted its borrowed page");
    for (unsigned i = 0; i < count; ++i) {
      auto byte = view.bytes[inside + i];
      if (view.xor_base) byte ^= view.xor_base[inside + i];
      require(byte == oracle[inside + i], "borrowed page differs from scalar authority");
    }
    require(std::all_of(value.begin(), value.end(), [](auto b) { return b == 0xa7; }),
            "borrowed resolution also wrote the output buffer");
  } else {
    require(!view.bytes && !view.xor_base, "compact resolution retained a borrowed pointer");
    require(std::equal(value.begin() + 1, value.begin() + 1 + count, oracle.begin() + inside),
            "compact result differs from scalar authority");
    require(value.front() == 0xa7 &&
        std::all_of(value.begin() + 1 + count, value.end(), [](auto b) { return b == 0xa7; }),
        "resolution widened the requested destination");
  }
}
void representation_matrix() {
  constexpr unsigned offsets[]{0, 1, 7, 8, 31, 56, 63, 64, 4095};
  constexpr unsigned sizes[]{1, 2, 4, 8, 16, 32, 63, 64, 128, 4096};
  for (bool seeded : {false, true}) for (bool changed : {false, true}) {
    Memory memory(64ULL << 30, 16 * page);
    if (seeded) memory.configure_seeded_field(0x571bce83d9ULL, 0, true);
    else memory.configure_qram_packed();
    if (changed) for (unsigned at : {0U, 7U, 31U, 63U, 127U, 4095U})
      memory.write_byte(base + at, memory.read_byte(base + at) ^ 0xa3);
    const auto oracle = scalar_page(memory, base);
    require(!memory.allocated_pages(), "compact fixture materialized a dense page");
    for (const auto inside : offsets) for (const auto count : sizes) {
      if (count > page - inside) continue;
      resolve_equals(memory, base + inside, count, Resolution::InlineValue, oracle, inside);
    }
    require(scalar_page(memory, base) == oracle, "compact reader changed input bytes");
    const auto dense = random_page(91);
    memory.write_block(base, dense.data(), dense.size());
    require(memory.resident_read_view(base, page).bytes != nullptr, "fixture is not dense");
    for (const auto inside : offsets) for (const auto count : sizes) {
      if (count > page - inside) continue;
      resolve_equals(memory, base + inside, count, Resolution::ResidentView, dense, inside);
    }
    require(memory.try_copy_to_implicit_page(base, base + page), "COW fixture could not share page");
    const auto shared = memory.resident_read_view(base + page, page).bytes;
    require(shared == memory.resident_read_view(base, page).bytes, "COW fixture was not shared");
    memory.write_byte(base + 7, dense[7] ^ 0xff);
    const auto updated = scalar_page(memory, base);
    require(memory.resident_read_view(base, page).bytes != shared, "write did not detach COW page");
    resolve_equals(memory, base + 7, 8, Resolution::ResidentView, updated, 7);
    resolve_equals(memory, base + page + 7, 8, Resolution::ResidentView, dense, 7);
  }
}
void rejected(Memory& memory, std::uint64_t address, unsigned count, bool null_output = false) {
  std::array<std::uint8_t, 32> bytes;
  bytes.fill(0x75);
  Memory::ResidentReadView view{bytes.data(), bytes.data()};
  const auto before = state(memory);
  require(memory.try_read_view_or_value(address, null_output ? nullptr : bytes.data(), count, view) ==
              Resolution::Unavailable, "unsupported range was resolved");
  require(!view.bytes && !view.xor_base, "rejected range exposed a stale borrowed pointer");
  require(std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == 0x75; }),
          "rejected range exposed a partial result");
  require(state(memory) == before, "rejected range changed RAM state");
}
struct Cell final : Ram::QuantumAuthority {
  mutable unsigned reads = 0;
  std::uint64_t at = base + 83;
  bool contains(std::uint64_t address) const noexcept override { return address == at; }
  std::vector<std::uint64_t> bound_addresses(std::uint64_t start, std::size_t count) const override {
    return at >= start && at - start < count ? std::vector<std::uint64_t>{at} : std::vector<std::uint64_t>{};
  }
  std::uint8_t read(std::uint64_t) const override { ++reads; throw std::runtime_error("unresolved cell"); }
  void write(const std::vector<std::pair<std::uint64_t, std::uint8_t>>&) override {
    throw std::runtime_error("test authority is read-only");
  }
  std::uint64_t revision() const noexcept override { return 1; }
  std::size_t state_bytes() const noexcept override { return 1; }
  void reset() noexcept override {}
};
void range_and_authority_guards() {
  Memory memory(8 * page, 16 * page);
  memory.configure_seeded_field(0x27dfc195, 0, true);
  rejected(memory, base, 0);
  rejected(memory, base, 8, true);
  rejected(memory, base + page - 7, 8);
  rejected(memory, memory.size(), 1);
  rejected(memory, UINT64_MAX - 1, 8);
  Memory partial(8 * page - 1, 16 * page);
  rejected(partial, 7 * page, 8); // No complete page can be borrowed.
  unsigned device_reads = 0, device_writes = 0;
  memory.attach_window(base + 64, 16, [&](auto) { ++device_reads; return std::uint8_t{0xab}; },
      [&](auto, auto) { ++device_writes; });
  rejected(memory, base + 1, 8); // The operand is RAM but its page is mixed RAM/MMIO.
  rejected(memory, base + 64, 8);
  require(!device_reads && !device_writes, "read probe invoked the device window");

  Memory quantum(8 * page, 16 * page);
  quantum.configure_seeded_field(0x8817, 0, true);
  auto cells = std::make_shared<Cell>();
  quantum.attach_quantum_authority(cells);
  rejected(quantum, base + 1, 8); // A borrowed page must exclude every bound cell.
  rejected(quantum, cells->at, 1);
  require(!cells->reads, "probe observed an unresolved external cell");
}
struct Backing final : Ram::PageBacking {
  std::map<std::uint64_t, Page> pages;
  unsigned reads = 0, writes = 0;
  void read(std::uint64_t index, std::uint8_t* value) override {
    ++reads; std::memcpy(value, pages.at(index).data(), page);
  }
  void write(std::uint64_t index, const std::uint8_t* value) override {
    ++writes; std::memcpy(pages[index].data(), value, page);
  }
  void discard(std::uint64_t index) noexcept override { pages.erase(index); }
  void reset() noexcept override { pages.clear(); }
};
void external_representations() {
  const auto dense = random_page(407);
  Memory media(8 * page, 16 * page);
  media.configure_seeded_field(57, media.size(), true);
  unsigned reads = 0;
  require(media.attach_readonly_media(page, [&](auto offset, auto* out, auto count) {
    ++reads; std::copy_n(dense.data() + offset, count, out); return true;
  }), "media fixture failed to attach");
  media.write_block(base, dense.data(), dense.size());
  require(media.reference_media_transfer(base, 0, dense.data(), dense.size()) == 1,
          "media fixture failed to acquire a reference");
  const auto before = reads;
  rejected(media, base + 3, 8);
  require(reads == before, "probe consulted external media");

  Memory connector(8 * page, 16 * page);
  connector.configure_seeded_field(57, connector.size(), true);
  connector.observe_connector_reads(true);
  Page mixed{};
  std::copy_n(dense.begin(), 1024, mixed.begin());
  for (unsigned word = 128; word < mixed.size() / 8; ++word) mixed[word * 8] = 1 + word % 15;
  connector.write_block(base, mixed.data(), mixed.size());
  require(connector.connector_pages() == 1, "fixture did not create its compact connector");
  const auto stats = connector.connector_reads();
  rejected(connector, base + 13, 8);
  const auto after = connector.connector_reads();
  require(stats.decodes == after.decodes && stats.materialized_bytes == after.materialized_bytes &&
          stats.field == after.field && stats.seed == after.seed, "probe executed a connector read");

  Memory backed(8 * page, 16 * page);
  backed.configure_qram_packed();
  auto backing = std::make_unique<Backing>();
  auto* host = backing.get();
  backed.attach_page_backing(std::move(backing));
  backed.write_block(base, dense.data(), dense.size());
  require(backed.adjust_payload_budget(0, 8) == Ram::BudgetAdjustment::Applied &&
          backed.metrics().spilled_pages == 1, "fixture did not spill");
  const auto writes = host->writes;
  rejected(backed, base + 7, 8);
  require(!host->reads && host->writes == writes, "probe touched a paging provider");
}
}

int main() {
  try {
    static_assert(Memory::kUsesStateRam, "test requires the actual QRAM authority");
    representation_matrix();
    range_and_authority_guards();
    external_representations();
    std::cout << "ETHER_READ_RESOLUTION_PASS checks=" << checks
              << " exact_ranges=1 dense_views=1 compact_values=1 cow=1 no_external_reads=1\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "ETHER_READ_RESOLUTION_FAIL " << error.what() << '\n';
    return 1;
  }
}
