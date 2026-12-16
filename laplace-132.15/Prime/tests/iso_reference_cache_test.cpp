#include "ether_iso_connectors.hpp"
#include "memory_fabric.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using Ram = cosmic_pc::EtherStateRam;
constexpr auto page = Ram::kPageSize;
constexpr auto slots = Ram::kMediaCachePages;
constexpr unsigned turns = 256;
using Bytes = std::array<std::uint8_t, page>;

void check(bool ok, const char* failure) {
  if (!ok) throw std::runtime_error(failure);
}

struct File {
  explicit File(unsigned seed) : handle(std::tmpfile()) {
    check(handle != nullptr, "tmpfile");
    std::mt19937 random(seed);
    for (auto& block : pages) {
      for (auto& byte : block) byte = static_cast<std::uint8_t>(random());
      check(std::fwrite(block.data(), 1, page, handle) == page, "fixture write");
    }
    check(!std::fflush(handle), "flush");
  }
  ~File() { std::fclose(handle); }
  bool read(std::uint64_t offset, std::uint8_t* out, std::size_t count) {
    return reverse_windows::read_optical_at(fileno(handle), offset, out, count, &preads);
  }
  FILE* handle;
  std::array<Bytes, slots + 1> pages;
  std::atomic<std::uint64_t> preads{0};
  bool valid = true;
};

void mount(Ram& ram, File& file, bool persist) {
  Ram::MediaIdentity validate;
  if (persist) validate = [&] { return file.valid; };
  check(ram.attach_readonly_media(file.pages.size() * page,
      [&](auto at, auto* into, auto bytes) { return file.read(at, into, bytes); }, {}, validate), "attach");
  for (std::size_t i = 0; i < file.pages.size(); ++i) {
    const auto at = i * page;
    ram.write_block(at, file.pages[i].data(), page);
    check(ram.reference_media_transfer(at, at, file.pages[i].data(), page) == 1, "reference transfer");
  }
}

enum class Mode { General, PerTurn, Persistent };

void bench(File& file, Mode mode) {
  const bool persist = mode == Mode::Persistent;
  Ram ram(64ULL << 30, 256 * page);
  ram.configure_seeded_field(0x37ABCDEF, ram.size(), true);
  mount(ram, file, persist);
  const auto initial = file.preads.load();
  std::uint64_t sum = 0;
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < turns; ++i) {
    const auto window = mode == Mode::General ? Ram::MediaReadWindow{} : ram.media_read_window();
    const auto at = i % page;
    const auto value = ram.read_byte(at);
    check(value == file.pages[0][at], "incorrect bytes");
    sum += value;
  }
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - start).count();
  const auto stats = ram.media_read_stats();
  const auto io = file.preads.load() - initial;
  check(io == (persist ? 1 : turns) && stats.source_reads == io &&
        stats.misses == (mode == Mode::General ? 0 : io) && stats.hits == turns - io, "benchmark counters");
  const char* name = persist ? "persistent" : (mode == Mode::General ? "general" : "per_turn");
  std::cout << "iso_workload mode=" << name
            << " turns=" << turns << " hits=" << stats.hits << " misses=" << stats.misses
            << " source_reads=" << stats.source_reads << " pread_calls=" << io
            << " byte_sum=" << sum << " host_us=" << us << '\n';
}

void correctness(File& first, File& second) {
  Ram ram(64ULL << 30, 256 * page);
  ram.configure_seeded_field(99, ram.size(), true);
  mount(ram, first, true);
  auto read = [&](std::uint64_t at) {
    const auto window = ram.media_read_window();
    return ram.read_byte(at);
  };
  const auto initial = first.preads.load();
  check(read(17) == first.pages[0][17] && read(17) == first.pages[0][17] &&
        first.preads == initial + 1, "two turns issued more than one pread");
  for (std::size_t i = 1; i < slots; ++i) check(read(i * page + 17) == first.pages[i][17], "warm slots");
  check(first.preads == initial + slots && read(17) == first.pages[0][17] &&
        first.preads == initial + slots, "page evicted before capacity");
  check(read(slots * page + 17) == first.pages[slots][17] && read(17) == first.pages[0][17] &&
        first.preads == initial + slots + 2, "cache cap did not evict and refill");
  // An alias is still a reference to the optical bytes after the guest modifies the first mapping.
  const auto alias = (slots + 1) * page;
  check(ram.try_copy_compact_page(0, alias), "copy optical reference");
  const auto changed = static_cast<std::uint8_t>(first.pages[0][17] ^ 0x5a);
  ram.write_byte(17, changed);
  check(read(17) == changed && read(alias + 17) == first.pages[0][17], "COW alias");
  first.valid = false;
  bool rejected = false;
  try { (void)read(alias + 17); } catch (const std::runtime_error&) { rejected = true; }
  check(rejected && read(17) == changed, "stale identity or COW invalidated");
  ram.reset_for_boot();
  mount(ram, second, true);
  check(first.pages[0][17] != second.pages[0][17] && read(17) == second.pages[0][17] &&
        read(17) == second.pages[0][17] && second.preads == 1, "same-size remount");
  std::cout << "iso_safety two_turns=2 two_turns_preads=1 slots=" << slots
            << " cache_payload_bytes=" << slots * page
            << " capacity_refill=pass cow_alias=pass stale_identity=pass same_size_remount=pass\n";
}
}  // namespace

int main() {
  File first(1307), second(251);
  bench(first, Mode::General);
  bench(first, Mode::PerTurn);
  bench(first, Mode::Persistent);
  correctness(first, second);
}
