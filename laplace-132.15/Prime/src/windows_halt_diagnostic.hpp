#pragma once

#include "x86_cpu.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iomanip>
#include <ostream>

namespace reverse_windows {

inline constexpr std::uint64_t kWindows2965HaltRva = 0x4bc880ULL;
inline constexpr std::uint64_t kWindows2965BugCheckDataRva = 0xc2b340ULL;
inline constexpr std::uint64_t kWindows2965ShutdownContextRva = 0xc4ae3cULL;

inline void write_unavailable_windows_halt(std::ostream& out) {
  out << R"({"bugcheck_code":null,"bugcheck_params":[null,null,null,null],)"
         R"("shutdown_context":null,"read_success":false})";
}

inline bool write_windows2965_halt_diagnostic(std::ostream& out, cosmic_pc::Cpu& cpu) {
  constexpr auto halt_rva = kWindows2965HaltRva;
  constexpr auto page_mask = ~std::uint64_t{0xfff};
  if (!cpu.is_long_mode() || cpu.cpl() != 0 || (cpu.eip >> 47) != 0x1ffff) return false;
  // KASLR preserves the offset within a page. Verify the candidate with
  // independent signatures before using any data RVA.
  const auto base = (cpu.eip & page_mask) - (halt_rva & page_mask);
  if (base > UINT64_MAX - 0xc4ae40ULL) return false;
  const auto halt = base + halt_rva;
  if (cpu.eip < halt || cpu.eip >= halt + 0x9c) return false;

  const auto read = [&](std::uint64_t va, auto& bytes) {
    for (unsigned offset = 0; offset < bytes.size();) {
      if (va > UINT64_MAX - offset) return false;
      const auto linear = va + offset;
      const auto count = std::min<unsigned>(bytes.size() - offset, 4096 - (linear & 4095));
      // Walk the active guest page tables without setting accessed or dirty bits.
      const auto physical = cpu.firmware_ram_page(linear, count, false);
      if (!physical || !cpu.try_read_ram_block(*physical,bytes.data() + offset,count)) return false;
      offset += count;
    }
    return true;
  };
  std::array<std::uint8_t,8> entry{}, poll{};
  std::array<std::uint8_t,5> fence{};
  if (!read(halt,entry) || !read(halt + 0x25,poll) || !read(base + 0x405faeULL,fence) ||
      entry != std::array<std::uint8_t,8>{0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83} ||
      poll != std::array<std::uint8_t,8>{0x39,0x3d,0x91,0xe5,0x78,0x00,0x74,0xdf} ||
      fence != std::array<std::uint8_t,5>{0x0f,0xae,0xe8,0xff,0xe0}) return false;

  const auto numeric = [](const auto* data, unsigned size) {
    std::uint64_t result = 0;
    for (unsigned i = 0; i < size; ++i) result |= std::uint64_t(data[i]) << (8 * i);
    return result;
  };
  const auto hex = [&](std::uint64_t value, unsigned width) {
    const auto fill = out.fill('0');
    out << "\"0x" << std::hex << std::setw(width) << value << std::dec << '"';
    out.fill(fill);
  };
  std::array<std::uint8_t,40> bugcheck{};
  std::array<std::uint8_t,4> shutdown{};
  const bool bugcheck_read = read(base + kWindows2965BugCheckDataRva, bugcheck);
  const bool shutdown_read = read(base + kWindows2965ShutdownContextRva, shutdown);

  const auto write_qword = [&](unsigned index) {
    if (bugcheck_read) hex(numeric(bugcheck.data() + index * 8, 8), 16);
    else out << "null";
  };
  out << "{\"bugcheck_code\":";
  write_qword(0);
  out << ",\"bugcheck_params\":[";
  for (unsigned i = 1; i < 5; ++i) {
    if (i != 1) out << ',';
    write_qword(i);
  }
  out << "],\"shutdown_context\":";
  if (shutdown_read) hex(numeric(shutdown.data(), 4), 8);
  else out << "null";
  out << ",\"read_success\":" << (bugcheck_read && shutdown_read ? "true" : "false") << '}';
  return true;
}

}  // namespace reverse_windows
