#pragma once

#include "x86_cpu.hpp"

#include <array>
#include <cstdint>
#include <exception>

namespace reverse_windows {

class WindowsBootReadiness {
 public:
  // Read through the user CR3 and its effective U/S bits while the CPU is
  // actually in long-mode CPL3. Interpreting KUSER alone never publishes readiness.
  static unsigned identify(cosmic_pc::Cpu& cpu) noexcept {
    if (!cpu.is_long_mode() || cpu.cpl() != 3 || cpu.halted || cpu.fault) return 0;
    std::array<std::uint8_t, 0x274> shared;
    try {
      const auto address = cpu.firmware_ram_page(0x7ffe0000, shared.size(), false);
      if (!address || !cpu.try_read_ram_block(*address, shared.data(), shared.size())) return 0;
    } catch (const std::exception&) {
      return 0;
    }

    const auto utf16 = [&](unsigned offset) {
      return unsigned(shared[offset]) | (unsigned(shared[offset + 1]) << 8);
    };
    const auto dword = [&](unsigned offset) {
      return std::uint32_t(utf16(offset)) | (std::uint32_t(utf16(offset + 2)) << 16);
    };
    const auto build = dword(0x260) & 0xffffU;
    if (build < 10240 || build > 19045 || dword(0x26c) != 10 || dword(0x270) != 0)
      return 0;

    const auto drive = utf16(0x30) | 0x20U;
    if (drive < 'a' || drive > 'z' || utf16(0x32) != ':' || utf16(0x34) != '\\' || !utf16(0x36))
      return 0;

    return build;
  }

  bool publish(const cosmic_pc::Cpu::UserExecution& user, unsigned id, std::uint64_t base) noexcept {
    if (!ready() && user.identity && user.step) {
      build_number_ = user.identity;
      first_userspace_step_ = base + user.step;
      user_cr3_ = user.cr3;
      processor_id_ = id;
    }
    return ready();
  }

  unsigned processor_id() const noexcept { return processor_id_; }
  std::uint64_t user_cr3() const noexcept { return user_cr3_; }
  bool ready() const noexcept { return build_number_ != 0; }
  unsigned build_number() const noexcept { return build_number_; }
  std::uint64_t first_userspace_step() const noexcept { return first_userspace_step_; }
  void reset() noexcept { *this = {}; }

 private:
  unsigned build_number_ = 0, processor_id_ = 0;
  std::uint64_t user_cr3_ = 0;
  std::uint64_t first_userspace_step_ = 0;
};

} // namespace reverse_windows
