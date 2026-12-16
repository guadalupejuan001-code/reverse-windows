#pragma once

#include "windows_bugcheck_capture.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <ctime>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace reverse_windows::kd_minidump {

// Windows MINIDUMP fields are little-endian and use 32-bit file-relative RVAs.
// Write the wire layout explicitly; the debugger host and guest ABIs can differ.
class Buffer {
 public:
  std::vector<std::uint8_t> data;

  std::uint32_t reserve(std::size_t bytes, std::size_t alignment = 4) {
    const auto start = (data.size() + alignment - 1) & ~(alignment - 1);
    // The complete dump has at most five 4 KiB pages and a fixed x64 context.
    if (start + bytes > 65536) throw std::length_error("El minidump excede el límite de captura.");
    data.resize(start + bytes);
    return static_cast<std::uint32_t>(start);
  }
  void put(std::uint32_t pos, std::uint64_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) data.at(pos + i) = std::uint8_t(value >> (8 * i));
  }
  void location(std::uint32_t pos, std::uint32_t length, std::uint32_t rva) {
    put(pos, length);
    put(pos + 4, rva);
  }
  std::uint32_t string16(const std::string& ascii) {
    const auto at = reserve(4 + 2 * (ascii.size() + 1));
    put(at, ascii.size() * 2);
    for (unsigned i = 0; i < ascii.size(); ++i) put(at + 4 + 2 * i, std::uint8_t(ascii[i]), 2);
    return at;
  }
};

struct Page {
  std::uint64_t va;
  std::array<std::uint8_t,4096> bytes{};
  std::uint32_t rva = 0;
};

// One virtual address space per file. Other vCPUs may map the very same virtual
// stack address to different bytes. A thread list with merged pages would lie.
inline std::vector<std::uint8_t> capture(const cosmic_pc::Cpu& cpu, unsigned id,
                                         unsigned logical_processors, std::uint64_t steps) {
  if (!cpu.is_long_mode()) throw std::invalid_argument("El volcado x64 requiere una vCPU en modo long64.");
  const auto identity = capture_windows_bugcheck(cpu, id, steps, true);
  const DiagnosticGuestMemory mem(cpu);
  const auto rsp = cpu.regs[cosmic_pc::Cpu::ESP];
  const auto stack_base = rsp & ~std::uint64_t{4095};
  std::vector<Page> pages;
  const auto read_page = [&](std::uint64_t address) {
    address &= ~std::uint64_t{4095};
    for (const auto& page : pages) if (page.va == address) return;
    Page page{address};
    if (mem.read(address, page.bytes.data(), page.bytes.size()).success)
      pages.push_back(std::move(page));
  };
  read_page(cpu.eip);
  read_page(rsp);
  if (stack_base <= UINT64_MAX - 4096) read_page(stack_base + 4096);
  read_page(cpu.gs_base);
  if (identity.identity_verified) read_page(identity.kernel_base);
  std::sort(pages.begin(), pages.end(), [](const Page& a, const Page& b) { return a.va < b.va; });

  Buffer b;
  constexpr std::uint32_t stream_count = 5;
  const auto header = b.reserve(32);
  const auto directories = b.reserve(stream_count * 12);
  b.put(header, 0x504d444d); // MDMP
  b.put(header + 4, 0xa793); // MINIDUMP_VERSION
  b.put(header + 8, stream_count);
  b.put(header + 12, directories);
  const auto timestamp = std::time(nullptr);
  if (timestamp > 0) b.put(header + 20, static_cast<std::uint64_t>(timestamp));
  unsigned index = 0;
  const auto stream = [&](unsigned type, unsigned size) {
    const auto rva = b.reserve(size);
    const auto directory = directories + 12 * index++;
    b.put(directory, type);
    b.location(directory + 4, size, rva);
    return rva;
  };

  const auto info = stream(7, 56); // MINIDUMP_SYSTEM_INFO
  b.put(info, 9, 2); // PROCESSOR_ARCHITECTURE_AMD64
  b.put(info + 6, logical_processors, 1);
  b.put(info + 20, 2); // VER_PLATFORM_WIN32_NT
  b.put(info + 24, b.string16(""));
  // A matching kernel binary can serve several Windows releases. Leave the
  // guest OS version and product type unspecified until observed independently.

  const auto thread_list = stream(3, 4 + 48);
  b.put(thread_list, 1);
  const auto thread = thread_list + 4;
  b.put(thread, id + 1); // Synthetic, nonzero debugger thread ID mapped in CommentStreamA.
  constexpr unsigned context_bytes = 1232;
  const auto context = b.reserve(context_bytes, 16);
  b.location(thread + 40, context_bytes, context);
  b.put(context + 48, 0x00100007); // AMD64_CONTROL | INTEGER | SEGMENTS, no invented FP/debug state
  using Cpu = cosmic_pc::Cpu;
  const unsigned segments[] = {Cpu::CS, Cpu::DS, Cpu::ES, Cpu::FS, Cpu::GS, Cpu::SS};
  for (unsigned i = 0; i < 6; ++i) b.put(context + 56 + 2*i, cpu.segments[segments[i]], 2);
  // Called at a quiescent boundary; the scoped lazy arithmetic flags are already settled.
  b.put(context + 68, cpu.eflags);
  for (unsigned i = 0; i < 16; ++i) b.put(context + 120 + 8*i, cpu.regs[i], 8);
  b.put(context + 248, cpu.eip, 8);

  const auto modules = stream(4, 4 + (identity.identity_verified ? 108 : 0));
  if (identity.identity_verified) {
    const auto& profile = kBugcheck2965Profile;
    b.put(modules, 1);
    const auto mod = modules + 4;
    b.put(mod, identity.kernel_base, 8);
    b.put(mod + 8, profile.image_size);
    b.put(mod + 12, profile.checksum);
    b.put(mod + 16, profile.timestamp);
    b.put(mod + 20, b.string16("ntoskrnl.exe"));
    constexpr char pdb_name[] = "ntkrnlmp.pdb";
    constexpr unsigned cv_bytes = 24 + sizeof(pdb_name);
    const auto cv = b.reserve(cv_bytes);
    b.put(cv, 0x53445352);
    std::copy(profile.rsds_guid.begin(), profile.rsds_guid.end(), b.data.begin() + cv + 4);
    b.put(cv + 20, profile.rsds_age);
    std::copy_n(pdb_name, sizeof(pdb_name), b.data.begin() + cv + 24);
    b.location(mod + 76, cv_bytes, cv);
  }

  // Some debugger backends service a read from only one MemoryList descriptor.
  // Coalesce adjacent captured VAs so a word or stack frame can span two pages.
  struct Range { unsigned first, count; };
  std::vector<Range> ranges;
  for (unsigned i = 0; i < pages.size(); ++i) {
    if (i && pages[i].va - pages[i - 1].va == 4096) ++ranges.back().count;
    else ranges.push_back({i, 1});
  }
  const auto memory = stream(5, static_cast<unsigned>(4 + 16 * ranges.size()));
  b.put(memory, ranges.size());
  for (unsigned i = 0; i < ranges.size(); ++i) {
    const auto range = ranges[i];
    const auto bytes = range.count * 4096;
    const auto rva = b.reserve(bytes, 16);
    const auto descriptor = memory + 4 + 16 * i;
    b.put(descriptor, pages[range.first].va, 8);
    b.location(descriptor + 8, bytes, rva);
    for (unsigned j = 0; j < range.count; ++j) {
      auto& page = pages[range.first + j];
      page.rva = rva + 4096 * j;
      std::copy(page.bytes.begin(), page.bytes.end(), b.data.begin() + page.rva);
    }
  }
  for (unsigned i = 0; i < pages.size(); ++i) {
    const auto& page = pages[i];
    if (page.va != stack_base) continue;
    const auto offset = static_cast<unsigned>(rsp - stack_base);
    const bool next_captured = i + 1 < pages.size() && pages[i + 1].va - stack_base == 4096;
    b.put(thread + 24, rsp, 8);
    b.location(thread + 32, (next_captured ? 8192U : 4096U) - offset, page.rva + offset);
    break;
  }

  std::ostringstream text;
  text << "REVERSE Windows triage, vCPU " << id << ", synthetic debugger thread " << id + 1
       << ", session_steps=" << steps << ", source CR3=0x" << std::hex << cpu.cr3
       << ", RIP=0x" << cpu.eip << ". Selected virtual pages; floating-point and debug registers omitted.";
  const auto comment = text.str();
  const auto comment_rva = stream(10, static_cast<unsigned>(comment.size() + 1));
  std::copy(comment.begin(), comment.end(), b.data.begin() + comment_rva);
  return std::move(b.data);
}
} // namespace reverse_windows::kd_minidump
