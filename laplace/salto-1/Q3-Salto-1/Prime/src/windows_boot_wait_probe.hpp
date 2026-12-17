#pragma once

#include "windows_bugcheck_capture.hpp"

#include <array>
#include <optional>

namespace reverse_windows {

// Host-only observation of the existing 19041.2965 startup barrier. The caller
// must already own the same CPU/DMA exclusion as windows_bugcheck_capture().
// This does not resolve an image, scan RAM, change the guest, or read MMIO.
struct WindowsBootWaitScalar {
  std::optional<std::uint64_t> value;
  std::optional<std::uint64_t> va;
  unsigned width = 0;
  const char* error = "not_attempted";
  GuestReadResult read{};
};

struct WindowsBootWaitProbe {
  bool quiescent = false, identity_verified = false, signatures_verified = false;
  bool budget_exhausted = false;
  unsigned scalar_reads = 0, signature_reads = 0;
  std::uint64_t session_steps = 0, captured_monotonic_ns = 0, duration_ns = 0;
  std::uint64_t identity_age_ns = 0, kernel_base = 0, rip = 0, cr3 = 0;
  const char* status = "unavailable";
  const char* error = "cached_identity_unavailable";
  WindowsBootWaitScalar barrier, processor_count, loader_block, loader_processor,
      startup_mailbox, startup_ready, wait_iterations;
};

namespace boot_wait_detail {
inline constexpr std::uint64_t kBudgetNs = 2'000'000;
inline constexpr std::uint32_t kCompareRva = 0x992289;
inline constexpr std::uint32_t kReleaseRva = 0xa4c666;
inline constexpr std::array<std::uint8_t,7> kCompareBytes{
    0x83,0x3d,0x98,0xa3,0x36,0x00,0x00};
inline constexpr std::array<std::uint8_t,7> kReleaseBytes{
    0x44,0x89,0x3d,0xbb,0xff,0x2a,0x00};

inline bool same_paging(const GuestPagingSnapshot& a, const GuestPagingSnapshot& b) noexcept {
  return a.cr0==b.cr0 && a.cr3==b.cr3 && a.cr4==b.cr4 && a.efer==b.efer &&
      a.a20==b.a20 && a.one_gib_pages==b.one_gib_pages && a.physical_bits==b.physical_bits;
}
}  // namespace boot_wait_detail

inline WindowsBootWaitProbe capture_windows_boot_wait_probe(
    const cosmic_pc::Cpu& cpu, const WindowsBugcheckCapture& identity,
    std::uint64_t session_steps, bool quiescent) {
  using namespace boot_wait_detail;
  WindowsBootWaitProbe result;
  result.quiescent=quiescent; result.session_steps=session_steps;
  result.captured_monotonic_ns=bugcheck_detail::monotonic_ns();
  const auto finish=[&]() {
    result.duration_ns=bugcheck_detail::monotonic_ns()-result.captured_monotonic_ns;
    return result;
  };
  // Refusing a live snapshot must not read CPU state, including paging fields.
  if(!quiescent) {result.error="quiescent_snapshot_required";return finish();}
  const auto& profile=kBugcheck2965Profile;
  if(!identity.quiescent || !identity.identity_verified ||
      !bugcheck_detail::kernel_address(identity.kernel_base) || (identity.kernel_base&0xffff) ||
      identity.kernel_base>UINT64_MAX-profile.image_size ||
      identity.bugcheck_va!=identity.kernel_base+profile.bugcheck_rva ||
      identity.shutdown_va!=identity.kernel_base+profile.shutdown_rva) {
    result.error="verified_2965_identity_required";return finish();
  }
  const DiagnosticGuestMemory memory(cpu);
  if(!same_paging(identity.paging,memory.snapshot())) {
    result.error="cached_identity_paging_mismatch";return finish();
  }
  result.identity_verified=true; result.kernel_base=identity.kernel_base;
  result.rip=cpu.eip; result.cr3=cpu.cr3;
  result.identity_age_ns=result.captured_monotonic_ns>=identity.captured_monotonic_ns ?
      result.captured_monotonic_ns-identity.captured_monotonic_ns : 0;
  const auto available=[&]() {
    if(bugcheck_detail::monotonic_ns()-result.captured_monotonic_ns<kBudgetNs) return true;
    result.budget_exhausted=true; return false;
  };
  const auto signature=[&](std::uint32_t rva,const auto& expected) {
    if(!available()) {result.error="probe_budget_exhausted";return false;}
    std::array<std::uint8_t,7> bytes{};
    ++result.signature_reads;
    const auto read=memory.read(result.kernel_base+rva,bytes.data(),bytes.size());
    if(!read.success) {result.error="instruction_signature_unreadable";return false;}
    if(bytes!=expected) {result.error="instruction_signature_mismatch";return false;}
    return true;
  };
  if(!signature(kCompareRva,kCompareBytes) || !signature(kReleaseRva,kReleaseBytes)) return finish();
  result.signatures_verified=true;
  const auto scalar=[&](WindowsBootWaitScalar& field,std::uint64_t va,unsigned width) {
    field.va=va; field.width=width;
    if(!available()) {field.error="probe_budget_exhausted";return;}
    std::array<std::uint8_t,8> bytes{};
    ++result.scalar_reads;
    field.read=memory.read(va,bytes.data(),width);
    if(!field.read.success) {field.error=guest_read_error_name(field.read.error);return;}
    field.value=bugcheck_detail::le(bytes.data(),width); field.error="ok";
  };
  const auto indirect=[&](WindowsBootWaitScalar& field,const WindowsBootWaitScalar& pointer,
                          std::uint64_t offset,unsigned width) {
    field.width=width;
    if(!pointer.value) {field.error="pointer_unavailable";return;}
    if(*pointer.value==0) {field.error="null_pointer";return;}
    if(*pointer.value>UINT64_MAX-offset || *pointer.value+offset>UINT64_MAX-(width-1)) {
      field.error="address_overflow";return;
    }
    scalar(field,*pointer.value+offset,width);
  };
  scalar(result.barrier,result.kernel_base+0xcfc628,4);
  scalar(result.processor_count,result.kernel_base+0xcfc404,4);
  scalar(result.loader_block,result.kernel_base+0xcfc460,8);
  indirect(result.loader_processor,result.loader_block,0x88,8);
  scalar(result.startup_mailbox,result.kernel_base+0xc49fb8,8);
  indirect(result.startup_ready,result.startup_mailbox,4,1);
  scalar(result.wait_iterations,result.kernel_base+0xc4bd04,4);
  std::array<WindowsBootWaitScalar*,7> fields{{&result.barrier,&result.processor_count,
      &result.loader_block,&result.loader_processor,&result.startup_mailbox,
      &result.startup_ready,&result.wait_iterations}};
  if(!memory.state_unchanged()) {
    for(auto* field:fields) {field->value.reset();field->error="paging_state_changed";}
    result.error="paging_state_changed";return finish();
  }
  const auto complete=std::all_of(fields.begin(),fields.end(),[](const auto* f){return f->value.has_value();});
  result.status=complete?"captured":"partial_read";
  result.error=complete?"ok":result.budget_exhausted?"probe_budget_exhausted":"one_or_more_fields_unavailable";
  return finish();
}

inline void write_windows_boot_wait_probe_json(std::ostream& out,const WindowsBootWaitProbe& probe) {
  using namespace bugcheck_detail;
  const auto flags=out.flags();const auto fill=out.fill();const auto width=out.width();
  out<<std::dec<<"{\"schema\":\"reverse-windows-boot-wait-probe-v1\",\"status\":";
  quoted(out,probe.status);out<<",\"error\":";
  if(std::string(probe.error)=="ok")out<<"null";else quoted(out,probe.error);
  out<<",\"session_steps\":";decimal_string(out,probe.session_steps);
  out<<",\"captured_monotonic_ns\":";decimal_string(out,probe.captured_monotonic_ns);
  out<<",\"duration_ns\":";decimal_string(out,probe.duration_ns);
  out<<",\"identity_age_ns\":";decimal_string(out,probe.identity_age_ns);
  out<<",\"quiescent\":"<<(probe.quiescent?"true":"false")
     <<",\"identity_verified\":"<<(probe.identity_verified?"true":"false")
     <<",\"signatures_verified\":"<<(probe.signatures_verified?"true":"false")
     <<",\"budget_exhausted\":"<<(probe.budget_exhausted?"true":"false")
     <<",\"budget_ns\":\"2000000\",\"scalar_reads\":"<<probe.scalar_reads
     <<",\"signature_reads\":"<<probe.signature_reads<<",\"kernel_base\":";
  if(probe.identity_verified)hex(out,probe.kernel_base);else out<<"null";
  out<<",\"rip\":";if(probe.identity_verified)hex(out,probe.rip);else out<<"null";
  out<<",\"cr3\":";if(probe.identity_verified)hex(out,probe.cr3);else out<<"null";
  const auto field=[&](const char* name,const WindowsBootWaitScalar& value) {
    out<<',';quoted(out,name);out<<":{\"value\":";
    if(value.value)decimal_string(out,*value.value);else out<<"null";
    out<<",\"value_hex\":";if(value.value)hex(out,*value.value,value.width*2);else out<<"null";
    out<<",\"va\":";if(value.va)hex(out,*value.va);else out<<"null";
    out<<",\"width\":"<<value.width<<",\"error\":";
    if(value.value)out<<"null";else quoted(out,value.error);
    out<<",\"physical_status\":";
    if(value.read.success || value.read.error!=GuestReadError::None)
      quoted(out,cosmic_pc::diagnostic_read_status_name(value.read.physical_status));
    else out<<"null";
    out<<'}';
  };
  field("barrier",probe.barrier);field("processor_count",probe.processor_count);
  field("loader_block",probe.loader_block);field("loader_processor",probe.loader_processor);
  field("startup_mailbox",probe.startup_mailbox);field("startup_ready",probe.startup_ready);
  field("wait_iterations",probe.wait_iterations);
  out<<'}';out.flags(flags);out.fill(fill);out.width(width);
}

}  // namespace reverse_windows
