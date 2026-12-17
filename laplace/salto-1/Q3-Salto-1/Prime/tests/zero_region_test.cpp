// Laplace 10, second chain: zeroing by region.
//
// The body of nt!KeZeroPages zeroes a range through one loop. The operator
// used to recognise that loop again for every 4 KiB page. By region it
// recognises it once, walks each mapping once, and hands every physically
// contiguous run to the memory as one rule. This test runs the same guest
// twice, instruction by instruction and by region, over mappings chosen to
// break a careless region: scattered 4 KiB frames, large pages, runs that end
// at a mapping edge, entries whose accessed or dirty bit is still clear, and
// budgets that cut the range anywhere. Registers, flags, retired steps, the
// zeroed frames, their neighbours and the page tables themselves must agree.
#include "pc_machine.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

constexpr std::uint64_t kMiB = 1ULL << 20, kPage = 4096;
constexpr std::uint64_t kRam = 32 * kMiB, kCode = 0xa000, kStack = 0x19000;
constexpr std::uint64_t kDirectory = 0x3000;            // the fixture's page directory: 2 MiB entries
constexpr std::uint64_t kTable = 0x7000;                // a page table for 4 KiB mappings
constexpr std::uint64_t kSmallSlot = 12, kLargeSlot = 10, kNextLargeSlot = 11;
constexpr std::uint64_t kSmallBase = kSmallSlot << 21;  // virtual range mapped by kTable
constexpr std::uint64_t kLargeBase = kLargeSlot << 21;  // virtual range mapped by large pages
constexpr std::uint64_t kPool = 4 * kMiB, kPoolPages = 1024;  // physical frames behind kTable
std::uint64_t checks = 0;

void require(bool condition, const std::string& problem) {
  ++checks;
  if (!condition) throw std::runtime_error(problem);
}

struct Random {
  std::uint64_t state;
  std::uint64_t next() noexcept {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545f4914f6cdd1dULL;
  }
  std::uint64_t below(std::uint64_t bound) noexcept { return next() % bound; }
  bool chance(unsigned percent) noexcept { return below(100) < percent; }
};

struct Scenario {
  bool large = false;                    // the range lies in 2 MiB mappings
  std::uint64_t start = 0, bytes = 0;    // virtual start and length of the fill
  std::vector<std::uint64_t> frames;     // physical frame of each 4 KiB page of the small slot
  std::vector<std::uint8_t> bits;        // accessed/dirty bits of each of those entries
  unsigned budget = 0, max_pages = 0;
  std::uint64_t seed = 0;
};

// The guest: enable SSE, then the body of nt!KeZeroPages (ntoskrnl 19041) and HLT.
constexpr std::uint8_t kGuest[] = {
    0x0f,0x20,0xe0, 0x0d,0x00,0x06,0x00,0x00, 0x0f,0x22,0xe0,
    0x0f,0x20,0xc0, 0x83,0xe0,0xfb, 0x83,0xc8,0x02, 0x0f,0x22,0xc0,
    0x66,0x0f,0xef,0xc0, 0xb8,0x80,0,0,0, 0x48,0xc1,0xea,0x07, 0x0f,0x1f,0x00,
    0x66,0x0f,0xe7,0x01, 0x66,0x0f,0xe7,0x41,0x10, 0x66,0x0f,0xe7,0x41,0x20, 0x66,0x0f,0xe7,0x41,0x30,
    0x48,0x03,0xc8, 0x66,0x0f,0xe7,0x41,0xc0, 0x66,0x0f,0xe7,0x41,0xd0,
    0x48,0xff,0xca, 0x66,0x0f,0xe7,0x41,0xe0, 0x66,0x0f,0xe7,0x41,0xf0, 0x75,0xd1, 0x0f,0xae,0xf8, 0xf4};

struct Outcome {
  std::array<std::uint64_t, 16> regs{};
  std::uint64_t rip = 0, steps = 0;
  std::uint32_t flags = 0;
  std::vector<std::uint8_t> memory;      // the frames, the large range and the page tables
  std::uint64_t operator_steps = 0, regions = 0, region_pages = 0;
  unsigned largest_region = 0;
};

Outcome run(const Scenario& scenario, bool by_region) {
  PcMachine pc(kRam);
  pc.cpu.memory.configure_seeded_field(0x5eed2026, kMiB, true);
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& cpu = pc.cpu;
  require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  pc.enable_boot_acceleration();
  // Identity 2 MiB pages for all RAM, then one slot through a 4 KiB table.
  for (std::uint64_t i = 1; i < kRam >> 21; ++i) cpu.write64(kDirectory + 8 * i, (i << 21) | 0xe3);
  for (std::uint64_t i = 0; i < 512; ++i)
    cpu.write64(kTable + 8 * i, (scenario.frames[i] * kPage) | 0x03 | scenario.bits[i]);
  cpu.write64(kDirectory + 8 * kSmallSlot, kTable | 0x23);

  // Give the memory different histories: dense bytes, a few changed bytes, pages already zero.
  Random random{scenario.seed};
  std::vector<std::uint8_t> block(kPage);
  for (std::uint64_t page = 0; page < kPoolPages; ++page) {
    const auto address = kPool + page * kPage;
    switch (random.below(4)) {
      case 0:
        for (auto& byte : block) byte = std::uint8_t(random.next());
        cpu.memory.write_block(address, block.data(), kPage);
        break;
      case 1: cpu.memory.write_block(address + random.below(kPage - 16), block.data(), 16); break;
      case 2: cpu.memory.fill(address, 0, kPage); break;
      default: break;  // seeded content
    }
  }
  for (std::uint64_t page = 0; page < 1024; page += 1 + random.below(5)) {
    for (auto& byte : block) byte = std::uint8_t(random.next());
    cpu.memory.write_block((kLargeSlot << 21) + page * kPage, block.data(), kPage);
  }

  cpu.memory.write_block(kCode, kGuest, sizeof(kGuest));
  cpu.eip = kCode;
  cpu.regs[Cpu::ESP] = kStack;
  cpu.regs[Cpu::ECX] = scenario.start;
  cpu.regs[Cpu::EDX] = scenario.bytes;
  cpu.eflags = 2;

  Outcome out;
  std::uint64_t guard = 0;
  while (!cpu.halted) {
    require(!cpu.fault && ++guard < 40'000'000, "the guest faulted or did not finish");
    if (by_region && cpu.zero_loop_batch_candidate()) {
      if (const auto steps = cpu.try_zero_loop_batch(scenario.budget, scenario.max_pages)) {
        out.operator_steps += steps;
        const auto pages = cpu.last_zero_fill_pages();
        require(pages >= 1 && pages <= scenario.max_pages, "a region passed its page limit");
        require(steps <= scenario.budget, "a region retired more than its grant");
        if (pages > 1) {
          ++out.regions;
          out.region_pages += pages;
          out.largest_region = std::max(out.largest_region, pages);
        }
        continue;
      }
    }
    const auto result = cpu.step();
    require(result == StepResult::Executed || result == StepResult::Halted, "the guest could not execute");
  }
  out.regs = cpu.regs;
  out.rip = cpu.eip;
  out.steps = cpu.instructions;
  out.flags = cpu.eflags;
  out.memory.resize((kPoolPages + 1024 + 8) * kPage);
  cpu.memory.read_block(kPool, out.memory.data(), kPoolPages * kPage);
  cpu.memory.read_block(kLargeSlot << 21, out.memory.data() + kPoolPages * kPage, 1024 * kPage);
  cpu.memory.read_block(0x1000, out.memory.data() + (kPoolPages + 1024) * kPage, 8 * kPage);
  return out;
}

Scenario make(Random& random, unsigned index) {
  Scenario scenario;
  scenario.seed = random.next();
  scenario.large = index % 3 == 0;
  // Frames: runs of consecutive frames in scattered order, so a region meets
  // both contiguous stretches and jumps.
  std::vector<std::uint64_t> order;
  for (std::uint64_t at = 0; at < 512;) {
    const auto run = std::min<std::uint64_t>(512 - at, 1 + random.below(random.chance(50) ? 4 : 96));
    order.push_back(at | (run << 32));
    at += run;
  }
  for (std::size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[random.below(i)]);
  const auto pool_base = kPool / kPage + (random.chance(50) ? 0 : 512);
  for (const auto piece : order)
    for (std::uint64_t i = 0; i < (piece >> 32); ++i) scenario.frames.push_back(pool_base + (piece & 0xffffffffU) + i);
  // Most entries are accessed and dirty already, as pages in use are. Some are not:
  // there the processor itself must set the bit, so the region has to end before them.
  scenario.bits.assign(512, 0x60);
  const unsigned unset = index % 4 == 1 ? 0 : unsigned(random.below(6));
  for (unsigned i = 0; i < unset; ++i) scenario.bits[random.below(512)] = random.chance(50) ? 0x20 : 0x00;

  const auto base = scenario.large ? kLargeBase : kSmallBase;
  const auto span_pages = scenario.large ? 1024U : 512U;  // the large range crosses into the next 2 MiB mapping
  const auto first = random.below(span_pages - 1);
  const auto pages = 1 + random.below(std::min<std::uint64_t>(span_pages - first, random.chance(60) ? 300 : 1024));
  // Starts are 16-byte aligned; some begin or end inside a page.
  const auto lead = random.chance(30) ? 128 * random.below(32) : 0;
  scenario.start = base + first * kPage + lead;
  auto bytes = pages * kPage - lead;
  if (random.chance(30) && bytes > kPage) bytes -= 128 * random.below(32);
  scenario.bytes = std::max<std::uint64_t>(bytes, 256);
  static constexpr unsigned limits[]{2, 3, 8, 64, 64, 512};
  scenario.max_pages = limits[random.below(std::size(limits))];
  switch (random.below(4)) {
    case 0: scenario.budget = 352 * (1 + unsigned(random.below(8))) + unsigned(random.below(352)); break;
    case 1: scenario.budget = 22 + unsigned(random.below(4000)); break;
    default: scenario.budget = 352 * 512; break;
  }
  return scenario;
}

void compare(const Scenario& scenario, unsigned index, Outcome& totals) {
  const auto stepped = run(scenario, false), region = run(scenario, true);
  const auto where = " (scenario " + std::to_string(index) + ", " + (scenario.large ? "large" : "small") +
      " pages, start " + std::to_string(scenario.start) + ", bytes " + std::to_string(scenario.bytes) + ", budget " +
      std::to_string(scenario.budget) + ", limit " + std::to_string(scenario.max_pages) + ")";
  require(region.regs == stepped.regs, "registers differ" + where);
  require(region.rip == stepped.rip && region.flags == stepped.flags, "RIP or flags differ" + where);
  require(region.steps == stepped.steps, "retired steps differ: " + std::to_string(region.steps) + " against " +
                                             std::to_string(stepped.steps) + where);
  if (region.memory != stepped.memory) {
    const auto at = std::size_t(std::mismatch(region.memory.begin(), region.memory.end(), stepped.memory.begin()).first -
                                region.memory.begin());
    require(false, "memory differs at byte " + std::to_string(at) + " of the compared image" + where);
  }
  require(stepped.operator_steps == 0, "the reference used the operator");
  totals.operator_steps += region.operator_steps;
  totals.steps += stepped.steps;
  totals.regions += region.regions;
  totals.region_pages += region.region_pages;
  totals.largest_region = std::max(totals.largest_region, region.largest_region);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const unsigned scenarios = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 0)) : 60;
    Random random{0x2e80c0de5eedULL};
    Outcome totals;
    for (unsigned index = 0; index < scenarios; ++index) compare(make(random, index), index, totals);
    // A whole large page, one grant: the region is the whole burst.
    Scenario whole;
    whole.large = true;
    whole.start = kLargeBase;
    whole.bytes = 2 * kMiB;
    whole.max_pages = 512;
    whole.budget = 352 * 512;
    whole.seed = 7;
    for (std::uint64_t i = 0; i < 512; ++i) whole.frames.push_back(kPool / kPage + i);
    whole.bits.assign(512, 0x60);
    Outcome large;
    compare(whole, scenarios, large);
    require(large.largest_region >= 500, "a large page was not zeroed as one region");
    require(totals.regions > scenarios / 2 && totals.operator_steps * 2 > totals.steps,
            "too little of the zeroing went through regions for this to test them");
    std::cout << "ZERO_REGION_PASS scenarios=" << scenarios + 1 << " checks=" << checks << " guest_steps="
              << totals.steps << " operator_steps=" << totals.operator_steps << " regions=" << totals.regions
              << " region_pages=" << totals.region_pages << " largest_region=" << totals.largest_region
              << " whole_large_page_region=" << large.largest_region << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "ZERO_REGION_FAIL " << error.what() << '\n';
    return 1;
  }
}
