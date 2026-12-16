#pragma once

#include "diagnostic_guest_memory.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <ostream>
#include <string>
#include <vector>

namespace reverse_windows {

// RVAs are bound to the PE/RSDS identity below. The esp.12.5 virtual base and
// CR3 are deliberately absent from production code. Add another profile only
// after checking its PE and matching symbols, not merely its Windows version.
struct BugcheckKernelProfile {
  std::uint32_t timestamp, image_size, checksum;
  std::array<std::uint8_t,16> rsds_guid;
  std::uint32_t rsds_age;
  std::uint32_t bugcheck_rva, shutdown_rva, halt_rva, halt_length;
  std::array<std::uint32_t,2> syscall_rvas;
  std::array<std::uint32_t,2> idt_rvas;
};

inline constexpr BugcheckKernelProfile kBugcheck2965Profile{
  0xf71f414aU, 0x1046000U, 0x00a6a325U,
  {0x0c,0x4d,0x28,0x89,0xac,0xa6,0x27,0xc8,0x4b,0x9a,0x44,0xbd,0x5a,0xf9,0x29,0x0b}, 1,
  0xc2b340U, 0xc4ae3cU, 0x4bc880U, 0x9cU,
  {0x40f000U,0xa19180U}, {0x407f00U,0x40b480U}
};

struct WindowsBugcheckCapture {
  bool identity_verified = false, read_success = false, halt_observed = false;
  bool quiescent = false, resolution_budget_exhausted = false;
  bool processor_scan_truncated = false;
  bool from_cache = false;
  std::uint64_t cache_age_ns = 0;
  unsigned inspected_processors = 0;
  unsigned processor_id = 0, candidates_checked = 0;
  std::uint64_t session_steps = 0, captured_monotonic_ns = 0, capture_duration_ns = 0;
  std::uint64_t rip = 0, lstar = 0, kernel_base = 0, bugcheck_va = 0, shutdown_va = 0;
  GuestPagingSnapshot paging{};
  std::array<std::uint8_t,40> bugcheck_raw{};
  std::array<std::uint8_t,4> shutdown_raw{};
  std::array<std::uint64_t,5> bugcheck_values{};
  std::uint32_t shutdown_value = 0;
  GuestReadResult bugcheck_read{}, shutdown_read{};
  std::string status = "unavailable", error = "not_captured", resolution_method;
  std::string resolution_read_error;
};

namespace bugcheck_detail {

inline std::uint64_t monotonic_ns() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline std::uint64_t le(const std::uint8_t* bytes, unsigned n) noexcept {
  std::uint64_t value = 0;
  for (unsigned i=0;i<n;++i) value |= std::uint64_t(bytes[i]) << (8*i);
  return value;
}
inline bool kernel_address(std::uint64_t address) noexcept {
  return (address >> 47) == 0x1ffff;
}
inline bool within(std::uint32_t rva, std::uint32_t count, std::uint32_t size) noexcept {
  return rva < size && count <= size-rva;
}

// All integers in the detailed JSON, including counters and timestamps, are
// quoted when they can exceed JavaScript's exact integer range.
inline void hex(std::ostream& out, std::uint64_t value, unsigned width=16) {
  const auto flags=out.flags(); const auto fill=out.fill(); const auto old_width=out.width();
  out << '"' << "0x" << std::hex << std::nouppercase << std::noshowbase
      << std::right << std::setfill('0') << std::setw(width) << value << '"';
  out.flags(flags); out.fill(fill); out.width(old_width);
}
inline void decimal_string(std::ostream& out, std::uint64_t value) {
  const auto flags=out.flags(); out << '"' << std::dec << value << '"'; out.flags(flags);
}
inline void bytes_hex(std::ostream& out, const std::uint8_t* bytes, std::size_t n) {
  constexpr char alphabet[]="0123456789abcdef";
  out << '"'; for(std::size_t i=0;i<n;++i) out << alphabet[bytes[i]>>4] << alphabet[bytes[i]&15]; out << '"';
}
// Error strings are controlled identifiers, but escape defensively because
// the public result type can also be populated by a caller.
inline void quoted(std::ostream& out, const std::string& value) {
  out << '"';
  for (unsigned char c:value) {
    if(c=='"'||c=='\\') out << '\\' << char(c);
    else if(c<32) { constexpr char h[]="0123456789abcdef"; out<<"\\u00"<<h[c>>4]<<h[c&15]; }
    else out << char(c);
  }
  out << '"';
}

struct IdentityCheck {
  bool verified = false, pe_seen = false;
  const char* error = "kernel_header_unreadable";
  GuestReadResult last_read{};
};

inline IdentityCheck verify_identity(const DiagnosticGuestMemory& memory, std::uint64_t base,
                                     const BugcheckKernelProfile& profile) {
  IdentityCheck result;
  if (!kernel_address(base) || (base & 0xffff) || base > UINT64_MAX-profile.image_size) {
    result.error="invalid_kernel_base"; return result;
  }
  const auto read=[&](std::uint64_t offset, auto& bytes) {
    result.last_read=memory.read(base+offset,bytes.data(),bytes.size());
    return result.last_read.success;
  };
  std::array<std::uint8_t,64> dos{};
  if(!read(0,dos)) return result;
  if(dos[0]!='M'||dos[1]!='Z') {result.error="missing_dos_signature";return result;}
  const auto pe=std::uint32_t(le(dos.data()+60,4));
  if(pe<64 || pe>0x10000) {result.error="invalid_pe_offset";return result;}
  std::array<std::uint8_t,264> nt{};
  if(!read(pe,nt)) return result;
  if(le(nt.data(),4)!=0x4550) {result.error="missing_pe_signature";return result;}
  result.pe_seen=true;
  if(le(nt.data()+4,2)!=0x8664 || le(nt.data()+24,2)!=0x20b ||
      le(nt.data()+6,2)==0 || le(nt.data()+6,2)>96 || le(nt.data()+20,2)<240) {
    result.error="unsupported_pe_layout";return result;
  }
  const auto* opt=nt.data()+24;
  const auto size=std::uint32_t(le(opt+56,4));
  const auto headers=std::uint32_t(le(opt+60,4));
  if(le(nt.data()+8,4)!=profile.timestamp || size!=profile.image_size ||
      le(opt+64,4)!=profile.checksum) {result.error="kernel_pe_identity_mismatch";return result;}
  if(headers<pe+nt.size() || headers>size || le(opt+108,4)<7 ||
      !within(profile.bugcheck_rva,40,size) || !within(profile.shutdown_rva,4,size)) {
    result.error="invalid_pe_bounds";return result;
  }
  const auto debug_rva=std::uint32_t(le(opt+112+6*8,4));
  const auto debug_size=std::uint32_t(le(opt+112+6*8+4,4));
  if(!debug_size || debug_size%28 || debug_size>28*64 || !within(debug_rva,debug_size,size)) {
    result.error="missing_or_invalid_codeview_directory";return result;
  }
  for(std::uint32_t offset=0;offset<debug_size;offset+=28) {
    std::array<std::uint8_t,28> debug{};
    if(!read(debug_rva+offset,debug)) {result.error="codeview_directory_unreadable";return result;}
    if(le(debug.data()+12,4)!=2) continue;
    const auto data_size=std::uint32_t(le(debug.data()+16,4));
    const auto data_rva=std::uint32_t(le(debug.data()+20,4));
    // The RVA, not PointerToRawData, addresses the loaded image.
    if(data_size<24 || data_size>4096 || !within(data_rva,data_size,size)) {
      result.error="invalid_rsds_bounds";return result;
    }
    std::array<std::uint8_t,24> rsds{};
    if(!read(data_rva,rsds)) {result.error="rsds_unreadable";return result;}
    if(le(rsds.data(),4)!=0x53445352) continue;
    if(!std::equal(profile.rsds_guid.begin(),profile.rsds_guid.end(),rsds.begin()+4) ||
        le(rsds.data()+20,4)!=profile.rsds_age) {result.error="kernel_rsds_identity_mismatch";return result;}
    result.verified=true; result.error="ok"; return result;
  }
  result.error="rsds_not_found"; return result;
}

inline void write_read(std::ostream& out, const GuestReadResult& read,
                       std::uint64_t va, const std::uint8_t* raw, unsigned size) {
  out << "{\"success\":" << (read.success?"true":"false") << ",\"state\":";
  quoted(out,read.success?"complete":read.error==GuestReadError::None?"not_attempted":"failed");
  out << ",\"va\":"; if(va) hex(out,va); else out<<"null";
  out << ",\"requested_bytes\":" << std::dec << size << ",\"inspected_bytes\":" << read.bytes_read;
  out << ",\"raw_le_hex\":"; if(read.success) bytes_hex(out,raw,size); else out<<"null";
  out << ",\"error\":"; if(read.success||read.error==GuestReadError::None) out<<"null"; else quoted(out,guest_read_error_name(read.error));
  out << ",\"physical_status\":"; quoted(out,cosmic_pc::diagnostic_read_status_name(read.physical_status));
  out << ",\"fault_va\":"; if(read.error!=GuestReadError::None) hex(out,read.fault_va); else out<<"null";
  out << ",\"entry_gpa\":"; if(read.level) hex(out,read.entry_address); else out<<"null";
  out << ",\"page_table_level\":" << read.level << ",\"spans\":[";
  for(std::size_t i=0;i<read.spans.size();++i) {
    const auto& span=read.spans[i]; if(i) out<<',';
    out<<"{\"va\":";hex(out,span.va);out<<",\"gpa\":";hex(out,span.gpa);
    out<<",\"bytes\":"<<span.length<<",\"page_size\":"<<span.page_size<<'}';
  }
  out<<"]}";
}

} // namespace bugcheck_detail

// Safe-point API: every CPU and all DMA writers sharing this RAM must already
// be quiescent. Never call from a signal handler. The caller owns the exclusion;
// this routine does bounded host reads and does not stop/run guest processors.
inline WindowsBugcheckCapture capture_windows_bugcheck(
    const cosmic_pc::Cpu& cpu, unsigned processor_id, std::uint64_t session_steps,
    bool quiescent) {
  using namespace bugcheck_detail;
  WindowsBugcheckCapture result;
  result.processor_id=processor_id;result.session_steps=session_steps;
  result.quiescent=quiescent;result.captured_monotonic_ns=monotonic_ns();
  const auto finish=[&]() {result.capture_duration_ns=monotonic_ns()-result.captured_monotonic_ns;return result;};
  // A refused live snapshot must not even read non-atomic CPU fields.
  if(!quiescent) {result.status="unsafe_snapshot";result.error="quiescent_snapshot_required";return finish();}
  result.rip=cpu.eip;result.lstar=cpu.diagnostic_lstar();
  const DiagnosticGuestMemory memory(cpu);result.paging=memory.snapshot();
  if(!(cpu.efer&0x400U)) {result.status="unsupported_mode";result.error="long_mode_paging_required";return finish();}
  const auto& profile=kBugcheck2965Profile;
  std::vector<std::uint64_t> attempted;
  attempted.reserve(profile.image_size/0x10000+10);
  bool saw_identity_mismatch=false;
  const auto candidate=[&](std::uint64_t base,const char* method) {
    if(monotonic_ns()-result.captured_monotonic_ns>=2'000'000ULL) {
      result.resolution_budget_exhausted=true;return false;
    }
    if(!kernel_address(base)||(base&0xffff)||base>UINT64_MAX-profile.image_size ||
        std::find(attempted.begin(),attempted.end(),base)!=attempted.end()) return false;
    attempted.push_back(base);++result.candidates_checked;
    const auto identity=verify_identity(memory,base,profile);
    if(identity.verified) {
      result.kernel_base=base;result.identity_verified=true;result.resolution_method=method;return true;
    }
    if(identity.pe_seen) {saw_identity_mismatch=true;result.error=identity.error;}
    if(!identity.last_read.success && identity.last_read.error!=GuestReadError::None)
      result.resolution_read_error=guest_read_error_name(identity.last_read.error);
    return false;
  };
  for(auto rva:profile.syscall_rvas) {
    if(kernel_address(result.lstar)&&result.lstar>=rva && candidate(result.lstar-rva,"lstar_and_verified_pe_rsds")) break;
  }
  if(!result.identity_verified) {
    for(unsigned i=0;i<2;++i) {
      const unsigned vector=i?14:0;
      if(cpu.idtr.limit < vector*16+15 || cpu.idtr.base>UINT64_MAX-(vector*16+15)) continue;
      std::array<std::uint8_t,16> gate{};
      if(!memory.read(cpu.idtr.base+vector*16,gate.data(),gate.size()).success) continue;
      const auto type=gate[5]&15;
      if(!(gate[5]&0x80)||(type!=14&&type!=15)) continue;
      const auto handler=le(gate.data(),2)|(le(gate.data()+6,2)<<16)|(le(gate.data()+8,4)<<32);
      if(kernel_address(handler)&&handler>=profile.idt_rvas[i] &&
          candidate(handler-profile.idt_rvas[i],i?"idt14_and_verified_pe_rsds":"idt0_and_verified_pe_rsds")) break;
    }
  }
  if(!result.identity_verified && kernel_address(result.rip)) {
    const auto page=result.rip&~std::uint64_t{4095};
    const auto halt_page=profile.halt_rva&~std::uint64_t{4095};
    if(page>=halt_page) candidate(page-halt_page,"halt_rip_and_verified_pe_rsds");
  }
  if(!result.identity_verified && kernel_address(result.rip)) {
    const auto aligned=result.rip&~std::uint64_t{0xffff};
    // This scan is bounded to one supported image's length (261 candidates),
    // not to the 64-GiB RAM or the complete kernel address space.
    for(std::uint64_t offset=0;offset<profile.image_size;offset+=0x10000) {
      if(result.resolution_budget_exhausted) break;
      if(aligned<offset || !kernel_address(aligned-offset)) break;
      const auto base=aligned-offset;
      // A nearby image with the right identity is not an RIP anchor if this
      // processor is executing beyond that image's last mapped RVA.
      if(result.rip-base>=profile.image_size) break;
      if(candidate(base,"rip_scan_and_verified_pe_rsds")) break;
    }
  }
  if(!result.identity_verified) {
    result.status="unresolved_kernel";
    if(result.resolution_budget_exhausted) result.error="kernel_resolution_time_budget_exhausted";
    else if(!saw_identity_mismatch) result.error="no_verified_kernel_in_supported_anchors";
    return finish();
  }
  if(!memory.state_unchanged()) {result.status="unavailable";result.error="paging_state_changed";return finish();}
  result.bugcheck_va=result.kernel_base+profile.bugcheck_rva;
  result.shutdown_va=result.kernel_base+profile.shutdown_rva;
  result.halt_observed=result.rip>=result.kernel_base+profile.halt_rva &&
      result.rip<result.kernel_base+profile.halt_rva+profile.halt_length;
  result.bugcheck_read=memory.read(result.bugcheck_va,result.bugcheck_raw.data(),result.bugcheck_raw.size());
  result.shutdown_read=memory.read(result.shutdown_va,result.shutdown_raw.data(),result.shutdown_raw.size());
  // Do not emit data after a changed address-space snapshot, including a
  // change after the first region and before the second.
  if(!memory.state_unchanged()) {
    result.bugcheck_read.success=result.shutdown_read.success=false;
    result.bugcheck_read.error=result.shutdown_read.error=GuestReadError::StateChanged;
    result.bugcheck_raw.fill(0);result.shutdown_raw.fill(0);
  }
  if(result.bugcheck_read.success) for(unsigned i=0;i<5;++i)
    result.bugcheck_values[i]=le(result.bugcheck_raw.data()+8*i,8);
  if(result.shutdown_read.success) result.shutdown_value=std::uint32_t(le(result.shutdown_raw.data(),4));
  result.read_success=result.bugcheck_read.success&&result.shutdown_read.success;
  result.status=result.read_success?"captured":result.bugcheck_read.success||result.shutdown_read.success?"partial_read":"read_failed";
  result.error=result.read_success?"ok":"one_or_more_globals_unreadable";
  return finish();
}

inline void write_windows_bugcheck_legacy_json(std::ostream& out,const WindowsBugcheckCapture& capture) {
  using namespace bugcheck_detail;
  out<<"{\"bugcheck_code\":";
  if(capture.bugcheck_read.success) hex(out,capture.bugcheck_values[0]);else out<<"null";
  out<<",\"bugcheck_params\":[";
  for(unsigned i=1;i<5;++i){if(i>1)out<<',';if(capture.bugcheck_read.success)hex(out,capture.bugcheck_values[i]);else out<<"null";}
  out<<"],\"shutdown_context\":";
  if(capture.shutdown_read.success)hex(out,capture.shutdown_value,8);else out<<"null";
  out<<",\"read_success\":"<<(capture.read_success?"true":"false")<<'}';
}

inline void write_windows_bugcheck_json(std::ostream& out,const WindowsBugcheckCapture& capture) {
  using namespace bugcheck_detail;
  const auto flags=out.flags();const auto fill=out.fill();const auto width=out.width();
  out<<std::dec;
  out<<"{\"schema\":\"reverse-windows-bugcheck-capture-v2\",\"implementation\":\"experimental\","
       "\"source\":\"guest_memory\",\"status\":";quoted(out,capture.status);
  out<<",\"error\":";if(capture.error=="ok")out<<"null";else quoted(out,capture.error);
  out<<",\"processor_id\":"<<capture.processor_id<<",\"session_steps\":";decimal_string(out,capture.session_steps);
  out<<",\"captured_monotonic_ns\":";decimal_string(out,capture.captured_monotonic_ns);
  out<<",\"capture_duration_ns\":";decimal_string(out,capture.capture_duration_ns);
  out<<",\"from_cache\":"<<(capture.from_cache?"true":"false")<<",\"cache_age_ns\":";
  decimal_string(out,capture.cache_age_ns);
  out<<",\"capture_over_2ms\":"<<(capture.capture_duration_ns>2'000'000ULL?"true":"false");
  out<<",\"inspected_processors\":"<<capture.inspected_processors
     <<",\"processor_scan_truncated\":"<<(capture.processor_scan_truncated?"true":"false");
  out<<",\"snapshot_consistency\":";quoted(out,capture.quiescent?"caller_quiescent_cpu_and_dma":"unverified");
  out<<",\"rip\":";hex(out,capture.rip);out<<",\"cr3\":";hex(out,capture.paging.cr3);
  out<<",\"cr3_root_gpa\":";hex(out,capture.paging.cr3&0x000ffffffffff000ULL);
  out<<",\"cr0\":";hex(out,capture.paging.cr0,8);out<<",\"cr4\":";hex(out,capture.paging.cr4,8);
  out<<",\"efer\":";hex(out,capture.paging.efer);out<<",\"physical_address_bits\":"<<capture.paging.physical_bits;
  out<<",\"kernel\":{\"identity_verified\":"<<(capture.identity_verified?"true":"false")<<",\"base\":";
  if(capture.identity_verified)hex(out,capture.kernel_base);else out<<"null";
  out<<",\"resolution_method\":";if(capture.identity_verified)quoted(out,capture.resolution_method);else out<<"null";
  out<<",\"candidates_checked\":"<<capture.candidates_checked<<",\"last_read_error\":";
  if(capture.resolution_read_error.empty())out<<"null";else quoted(out,capture.resolution_read_error);
  out<<",\"resolver_budget_ns\":\"2000000\",\"resolution_budget_exhausted\":"
     <<(capture.resolution_budget_exhausted?"true":"false");
  out<<",\"expected_profile\":{\"name\":\"ntkrnlmp-19041.2965\",\"pe_timestamp\":\"0xf71f414a\","
       "\"size_of_image\":\"0x01046000\",\"pe_checksum\":\"0x00a6a325\","
       "\"rsds_guid\":\"89284d0c-a6ac-c827-4b9a-44bd5af9290b\",\"rsds_age\":1}}";
  out<<",\"KiBugCheckData\":";write_read(out,capture.bugcheck_read,capture.bugcheck_va,capture.bugcheck_raw.data(),40);
  out<<",\"HalpShutdownContext\":";write_read(out,capture.shutdown_read,capture.shutdown_va,capture.shutdown_raw.data(),4);
  out<<",\"decoded\":";write_windows_bugcheck_legacy_json(out,capture);
  out<<",\"raw_44_bytes_le_hex\":";
  if(capture.read_success) {
    std::array<std::uint8_t,44> joined{};
    std::copy(capture.bugcheck_raw.begin(),capture.bugcheck_raw.end(),joined.begin());
    std::copy(capture.shutdown_raw.begin(),capture.shutdown_raw.end(),joined.begin()+40);
    bytes_hex(out,joined.data(),joined.size());
  }else out<<"null";
  out<<",\"raw_44_order\":[\"KiBugCheckData[40]\",\"HalpShutdownContext[4]\"]";
  out<<",\"halt_routine_observed\":"<<(capture.halt_observed?"true":"false")<<",\"nonzero_bugcheck_data\":";
  if(capture.bugcheck_read.success)out<<(capture.bugcheck_values[0]?"true":"false");else out<<"null";
  out<<",\"new_bugcheck_confirmed\":false,\"interpretation\":\"memory_snapshot_only_not_proof_of_new_bugcheck\"}";
  out.flags(flags);out.fill(fill);out.width(width);
}

} // namespace reverse_windows
