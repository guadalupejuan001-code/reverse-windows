#pragma once
#include "windows_bugcheck_capture.hpp"

#include <algorithm>
#include <iterator>

namespace reverse_windows::kd_nt_symbols {

struct Function {
  std::uint32_t first, end, primary;
  const char* name;
};
#include "kd_nt_symbol_ranges.inc"

constexpr bool profile_matches_index() {
  if (kBugcheck2965Profile.rsds_age != index_age) return false;
  for (unsigned i = 0; i < index_guid.size(); ++i)
    if (index_guid[i] != kBugcheck2965Profile.rsds_guid[i]) return false;
  return true;
}
static_assert(profile_matches_index(), "Regenerate the NT symbol index for this PE/RSDS profile.");

inline const Function* function_at(std::uint32_t rva) {
  auto next = std::upper_bound(std::begin(functions), std::end(functions), rva,
      [](std::uint32_t value, const Function& entry) { return value < entry.first; });
  if (next == std::begin(functions)) return nullptr;
  const auto& entry = *std::prev(next);
  return rva < entry.end ? &entry : nullptr;
}

// The candidate base may come from another CPU. Resolve it again within this
// CPU's CR3 and ensure RIP is readable before publishing a function name.
inline void write(std::ostream& out, const cosmic_pc::Cpu& cpu, std::uint64_t base) {
  if (base && cpu.is_long_mode() && cpu.eip >= base && cpu.eip-base < kBugcheck2965Profile.image_size) {
    const auto rva = static_cast<std::uint32_t>(cpu.eip - base);
    if (const auto* entry = function_at(rva)) {
      const DiagnosticGuestMemory memory(cpu);
      std::uint8_t at_rip = 0;
      if (memory.read(cpu.eip, &at_rip, 1).success &&
          bugcheck_detail::verify_identity(memory, base, kBugcheck2965Profile).verified) {
        out << "{\"name\":";
        bugcheck_detail::quoted(out, entry->name);
        out << ",\"displacement\":" << std::dec << (rva - entry->primary) << '}';
        return;
      }
    }
  }
  out << "null";
}
} // namespace reverse_windows::kd_nt_symbols
