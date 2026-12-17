#pragma once

#include "x86_cpu.hpp"

#include <cstdint>
#include <ostream>

// How the virtual processor presents itself to Windows. It is always a
// physical Intel-compatible processor: it never says it runs under a
// hypervisor. A level keeps every promise of the levels below it, ordered by
// how much of Windows' behaviour each one changes, so that a boot that stops
// can step down one level and try again.
namespace reverse_windows {

struct ProcessorIdentity {
  enum Level : unsigned {
    // Family 6, model 23, stepping 10 with nothing declared: the processor
    // every earlier build booted Windows on.
    kClassic = 0,
    // It does not leak across privilege, and REP MOVSB/STOSB are its fast
    // way to move a block.
    kNoLeaks = 1,
    // Its counter ticks at one rate on every processor, halted or not.
    kTrustedClock = 2,
    // Its local APIC timers keep counting while halted.
    kOwnTimers = 3,
    // A signature of no processor this Windows has a rule for, so that it is
    // judged by what it declares, and firmware dated the day it was made.
    kBornToday = 4,
  };
  static constexpr unsigned kHighest = kBornToday;

  // Family 6, model C9h, stepping 6: month 12, day 9, year ..6.
  static constexpr std::uint32_t kBornTodaySignature = 0x000c0696U;
  static constexpr const char* kClassicFirmwareDate = "12/03/2026";
  static constexpr const char* kBornTodayFirmwareDate = "12/09/2026";

  static constexpr unsigned clamp(unsigned level) noexcept { return level > kHighest ? kHighest : level; }

  static cosmic_pc::Cpu::Declared declared(unsigned level) noexcept {
    level = clamp(level);
    cosmic_pc::Cpu::Declared result;
    result.no_transient_leaks = result.fast_strings = level >= kNoLeaks;
    result.invariant_timestamp = level >= kTrustedClock;
    result.apic_timer_always_running = level >= kOwnTimers;
    if (level >= kBornToday) result.signature = kBornTodaySignature;
    return result;
  }

  static constexpr const char* name(unsigned level) noexcept {
    switch (clamp(level)) {
      case kClassic: return "classic-2008";
      case kNoLeaks: return "no-leaks";
      case kTrustedClock: return "trusted-clock";
      case kOwnTimers: return "own-timers";
      default: return "born-today";
    }
  }

  static bool born_today(const cosmic_pc::Cpu& cpu) noexcept {
    return cpu.declared().signature == kBornTodaySignature;
  }
  static const char* firmware_date(const cosmic_pc::Cpu& cpu) noexcept {
    return born_today(cpu) ? kBornTodayFirmwareDate : kClassicFirmwareDate;
  }

  // The level whose promises are exactly the ones this processor declares,
  // or kHighest + 1 when it declares some other combination.
  static unsigned level_of(const cosmic_pc::Cpu& cpu) noexcept {
    const auto& now = cpu.declared();
    for (unsigned level = 0; level <= kHighest; ++level) {
      const auto want = declared(level);
      if (want.signature == now.signature && want.invariant_timestamp == now.invariant_timestamp &&
          want.apic_timer_always_running == now.apic_timer_always_running &&
          want.fast_strings == now.fast_strings && want.no_transient_leaks == now.no_transient_leaks)
        return level;
    }
    return kHighest + 1;
  }

  // The declared promises and how often the guest used them, summed over
  // every processor by the caller. Keys are unique to this object.
  static void write_json(std::ostream& out, const cosmic_pc::Cpu& cpu, const cosmic_pc::Cpu::DeclaredUse& use) {
    const auto level = level_of(cpu);
    const auto& declared = cpu.declared();
    const auto flag = [](bool value) { return value ? "true" : "false"; };
    const auto signature = declared.signature;
    out << "{\"identity_level\":" << level << ",\"identity_name\":\""
        << (level <= kHighest ? name(level) : "custom") << "\",\"identity_family\":" << ((signature >> 8) & 15U)
        << ",\"identity_model\":" << ((((signature >> 16) & 15U) << 4) | ((signature >> 4) & 15U))
        << ",\"identity_stepping\":" << (signature & 15U)
        << ",\"identity_hypervisor_declared\":false"
        << ",\"identity_invariant_timestamp\":" << flag(declared.invariant_timestamp)
        << ",\"identity_apic_timer_always_running\":" << flag(declared.apic_timer_always_running)
        << ",\"identity_fast_strings\":" << flag(declared.fast_strings)
        << ",\"identity_no_transient_leaks\":" << flag(declared.no_transient_leaks)
        << ",\"identity_firmware_date\":\"" << firmware_date(cpu) << '"'
        << ",\"identity_timestamp_reads\":" << use.timestamp_reads
        << ",\"identity_arch_capabilities_reads\":" << use.arch_capabilities_reads
        << ",\"identity_address_space_loads\":" << use.address_space_loads
        << ",\"identity_power_leaf_queries\":" << use.power_leaf_queries
        << ",\"identity_advanced_power_leaf_queries\":" << use.advanced_power_leaf_queries << '}';
  }
};

}  // namespace reverse_windows
