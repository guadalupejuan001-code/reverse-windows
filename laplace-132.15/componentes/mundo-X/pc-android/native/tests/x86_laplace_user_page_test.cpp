// Laplace's acting requests (the gzip stream, a decoder it answers) write a
// user output page under the control bus. A page-table watch is a hashed
// bucket, so an ordinary output page often shares one while other processors
// walk page tables. An acting request drops the cached translations and
// writes, as a guest store there does; an observation still refuses (5).
#include "../pc_machine.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::MemoryFabric;
using cosmic_pc::PcMachine;

unsigned checks = 0;
void check(bool ok, const char* reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

constexpr std::uint64_t kTables = 0x40000, kOutput = 0x123000;

std::size_t bucket(std::uint64_t page) {
  return std::size_t((page ^ (page >> 6) ^ (page >> 12)) % 4096);
}
}  // namespace

int main() {
  try {
    PcMachine machine;
    machine.boot_long_mode_demo();
    machine.run(4000);
    auto& cpu = machine.cpu;
    check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
    cpu.enable_page_translation_cache();
    // User-accessible 4 KiB identity map of the first 2 MiB, accessed and dirty.
    cpu.write64(kTables, (kTables + 0x1000) | 0x67);
    cpu.write64(kTables + 0x1000, (kTables + 0x2000) | 0x67);
    cpu.write64(kTables + 0x2000, (kTables + 0x3000) | 0x67);
    for (std::uint64_t i = 0; i < 512; ++i) cpu.write64(kTables + 0x3000 + i * 8, (i * 0x1000) | 0x67);
    cpu.cr3 = kTables;
    cpu.segments[Cpu::CS] |= 3;
    check(cpu.cpl() == 3, "the fixture is not in ring 3");

    unsigned why = 0;
    auto page = cpu.laplace_user_page(kOutput, true, &why);
    check(page && *page == kOutput, "an ordinary user output page was refused");

    // Watch a page-table page that shares the output page's bucket.
    std::uint64_t alias = kOutput / MemoryFabric::kPageSize + 1;
    while (bucket(alias) != bucket(kOutput / MemoryFabric::kPageSize)) ++alias;
    cpu.memory.watch_page_table(alias * MemoryFabric::kPageSize);
    check(cpu.memory.may_touch_page_tables(kOutput, 4096), "the colliding watch was not set");

    why = 0;
    page = cpu.laplace_user_page(kOutput, true, &why, false);
    check(!page && why == 5, "an observation wrote through a page-table watch");
    check(cpu.memory.may_touch_page_tables(kOutput, 4096), "an observation dropped the translations");

    why = 0;
    page = cpu.laplace_user_page(kOutput, true, &why);
    check(page && *page == kOutput && !why, "an acting request refused a page that only shares a watch");
    check(!cpu.memory.may_touch_page_tables(kOutput, 4096),
          "the acting request kept the stale translations it writes past");

    // A read never needed the watch.
    cpu.memory.watch_page_table(alias * MemoryFabric::kPageSize);
    page = cpu.laplace_user_page(kOutput, false, &why);
    check(page && *page == kOutput, "a read was refused for a page-table watch");
    std::cout << "X86_LAPLACE_USER_PAGE_PASS checks=" << checks << "\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "X86_LAPLACE_USER_PAGE_FAIL " << error.what() << "\n";
    return 1;
  }
}
