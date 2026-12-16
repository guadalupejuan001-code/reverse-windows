#pragma once

#include "windows_bugcheck_capture.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>

namespace reverse_windows {

struct WindowsPnpDevice {
  unsigned state, problem, problem_status;
  std::optional<std::string> service;
};

struct WindowsPnpProbe {
  const char* status = "identity_unavailable";
  std::optional<unsigned> boot_drivers_initialized;
  std::optional<unsigned> io_init_fail_code;
  std::optional<bool> root_present;
  std::optional<WindowsPnpDevice> nvme, xhci, gpu;
  unsigned nodes_read = 0;
  std::uint64_t captured_monotonic_ns = 0, session_steps = 0;
};

// Layout from the public ntkrnlmp.pdb matched by kBugcheck2965Profile.
// A missing node is definitive only when status is complete or root_not_created.
inline WindowsPnpProbe capture_windows_pnp_probe(const cosmic_pc::Cpu& cpu,
                                                 const WindowsBugcheckCapture& identity,
                                                 bool quiescent) {
  using namespace bugcheck_detail;
  WindowsPnpProbe out;
  if (!quiescent || !identity.quiescent || !identity.identity_verified ||
      !kernel_address(identity.kernel_base) || (identity.kernel_base & 0xffff) ||
      identity.kernel_base > UINT64_MAX - kBugcheck2965Profile.image_size ||
      identity.bugcheck_va != identity.kernel_base + kBugcheck2965Profile.bugcheck_rva)
    return out;
  DiagnosticGuestMemory mem(cpu);
  const auto& pt = mem.snapshot();
  if (pt.cr3 != identity.paging.cr3 || pt.cr0 != identity.paging.cr0 ||
      pt.cr4 != identity.paging.cr4 || pt.efer != identity.paging.efer ||
      pt.a20 != identity.paging.a20 || pt.physical_bits != identity.paging.physical_bits ||
      pt.one_gib_pages != identity.paging.one_gib_pages) {
    out.status = "paging_changed";
    return out;
  }
  out.captured_monotonic_ns = monotonic_ns();
  constexpr unsigned max_nodes = 128;
  constexpr std::uint64_t max_ns = 2'000'000;
  std::array<std::uint8_t,8> raw{};
  if (mem.read(identity.kernel_base + 0xc44c59,raw.data(),1).success)
    out.boot_drivers_initialized = raw[0];
  if (mem.read(identity.kernel_base + 0xc46fa8,raw.data(),4).success)
    out.io_init_fail_code = static_cast<unsigned>(le(raw.data(),4));
  if (!mem.read(identity.kernel_base + 0xc44c38,raw.data(),8).success) {
    out.status = "root_unreadable";
    return out;
  }
  const auto root = le(raw.data(),8);
  out.root_present = root != 0;
  if (!root) {out.status = "root_not_created"; return out;}

  // Windows uses counted UTF-16 strings. Only the ASCII PCI prefix and
  // service name are needed; never walk an unbounded guest string.
  const auto read_string = [&](const std::uint8_t* desc, bool prefix) -> std::optional<std::string> {
    const auto bytes = unsigned(le(desc,2));
    const auto address = le(desc+8,8);
    if (bytes & 1 || bytes > le(desc+2,2) || (bytes && !kernel_address(address))) return {};
    std::array<std::uint8_t,128> text{};
    if (!prefix && bytes > text.size()) return {};
    const auto n = std::min<unsigned>(bytes,prefix ? 44 : text.size());
    if (n && !mem.read(address,text.data(),n).success) return {};
    std::string result;
    for (unsigned i=0;i<n;i+=2) {
      const auto ch = le(text.data()+i,2);
      result.push_back(ch >= 32 && ch < 127 ? static_cast<char>(ch) : '?');
    }
    return result;
  };
  std::array<std::uint64_t,max_nodes+1> pending{};
  std::array<std::uint64_t,max_nodes> seen{};
  unsigned count = 1;
  pending[0] = root;
  out.status = "complete";
  while (count) {
    if (out.nodes_read == max_nodes || monotonic_ns()-out.captured_monotonic_ns >= max_ns) {
      out.status = "budget_exhausted"; break;
    }
    const auto ptr = pending[--count];
    const auto end = seen.begin()+out.nodes_read;
    if (!kernel_address(ptr) || (ptr & 7) || std::find(seen.begin(),end,ptr) != end) {
      out.status = "invalid_tree"; break;
    }
    std::array<std::uint8_t,0x19c> node{};
    if (!mem.read(ptr,node.data(),node.size()).success) {out.status="node_unreadable"; break;}
    seen[out.nodes_read++] = ptr;
    const auto sibling = le(node.data(),8), child = le(node.data()+8,8);
    if (sibling) pending[count++] = sibling;
    if (child) pending[count++] = child;
    auto id = read_string(node.data()+0x28,true);
    if (!id) {out.status="instance_unreadable"; continue;}
    for (auto& ch : *id) if (ch >= 'a' && ch <= 'z') ch -= 'a'-'A';
    const bool nvme = *id == "PCI\\VEN_5257&DEV_0001&" || *id == "PCI\\VEN_5257&DEV_0001\\";
    const bool xhci = *id == "PCI\\VEN_5257&DEV_0002&" || *id == "PCI\\VEN_5257&DEV_0002\\";
    const bool gpu = *id == "PCI\\VEN_1B36&DEV_C083&" || *id == "PCI\\VEN_1B36&DEV_C083\\";
    if (nvme || xhci || gpu) {
      auto& device = nvme ? out.nvme : (xhci ? out.xhci : out.gpu);
      device = WindowsPnpDevice{unsigned(le(node.data()+0x12c,4)),
                                unsigned(le(node.data()+0x194,4)),
                                unsigned(le(node.data()+0x198,4)),
                                read_string(node.data()+0x38,false)};
    }
  }
  return out;
}

inline void write_windows_pnp_json(std::ostream& out,const WindowsPnpProbe& p) {
  const auto flags=out.flags();
  out << std::dec << "{\"status\":\"" << p.status << "\",\"nodes_read\":" << p.nodes_read
      << ",\"capture_session_steps\":";
  if (p.captured_monotonic_ns) out << p.session_steps; else out << "null";
  out << ",\"boot_drivers_initialized\":";
  if (p.boot_drivers_initialized) out << *p.boot_drivers_initialized; else out << "null";
  out << ",\"io_init_fail_code\":";
  if (p.io_init_fail_code) out << *p.io_init_fail_code; else out << "null";
  out << ",\"root_present\":";
  if (p.root_present) out << (*p.root_present ? "true" : "false"); else out << "null";
  const auto device = [&](const char* name,const std::optional<WindowsPnpDevice>& value) {
    out << ",\"" << name << "\":";
    if (!value) {out << "null"; return;}
    out << "{\"state\":" << value->state << ",\"problem\":" << value->problem
        << ",\"problem_status\":" << value->problem_status << ",\"service\":";
    if (value->service) bugcheck_detail::quoted(out,*value->service); else out << "null";
    out << '}';
  };
  device("nvme",p.nvme); device("xhci",p.xhci); device("gpu",p.gpu); out << '}';
  out.flags(flags);
}

} // namespace reverse_windows
