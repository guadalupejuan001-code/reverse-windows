#pragma once

#include "windows_bugcheck_capture.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace reverse_windows {

// What Windows hands to a user-mode exception handler, read at the moment the
// kernel returns to ntdll!KiUserExceptionDispatcher. A sampler that looks at
// the processors every 250 ms does not see an access violation; this does,
// with the code, the address, the registers and the bytes at the instruction.
//
// The kernel address of the pointer to that dispatcher is bound to the PE/RSDS
// identity of kBugcheck2965Profile. In that image nt!KiDispatchException, at
// RVA 0x2e7710, ends its user-mode path with
//   1402e7bc3  mov [r14+0x180], r15          ; TrapFrame.Rsp = the new frame
//   1402e7bd7  mov rax, [rip+0xa14f02]       ; -> 0x140cfcae0
//   1402e7bde  mov [r14+0x168], rax          ; TrapFrame.Rip
// and builds the frame as CONTEXT (0x4d0), CONTEXT_EX (0x20), EXCEPTION_RECORD:
//   1402e7aab  add rax, -0xa0                ; EXCEPTION_RECORD below the machine frame
//   1402e7ab5  lea r9, [rax-0x20]            ; CONTEXT_EX
//   1402e7abd  lea r15, [r9-0x4d0]           ; CONTEXT, the user RSP
// Another kernel build needs its own profile; an unverified identity leaves
// the observer disabled.
struct WindowsUserExceptionLayout {
  static constexpr std::uint32_t dispatcher_pointer_rva = 0xcfcae0;
  static constexpr unsigned context_bytes = 0x4d0, record_offset = 0x4f0, record_bytes = 0x98;
  static constexpr unsigned context_segcs = 0x38, context_eflags = 0x44, context_rax = 0x78, context_rip = 0xf8;
  static constexpr unsigned teb_peb = 0x60, peb_ldr = 0x18, peb_parameters = 0x20;
  static constexpr unsigned ldr_load_order = 0x10, entry_base = 0x30, entry_size = 0x40, entry_name = 0x58;
  static constexpr unsigned parameters_image_path = 0x60;
};

// Codes that end a program unless a handler expects them: the NTSTATUS
// errors of the system facility (access violation, in-page error, illegal
// instruction, divide error, stack overflow, fail fast...) and the guard page,
// misalignment, breakpoint and single-step exceptions. C++ (0xe06d7363) and
// CLR exceptions are thrown on purpose and are not counted here.
inline bool windows_severe_exception(std::uint32_t code) noexcept {
  return (code & 0xffff0000U) == 0xc0000000U || (code >= 0x80000001U && code <= 0x80000004U);
}

namespace windows_user_detail {

struct ProcessNames {
  std::uint64_t module_base = 0;
  std::uint32_t module_size = 0;
  std::string module, image;
};

// The image of the current process (PEB.ProcessParameters.ImagePathName) and
// the loaded module that contains `address`, read through the guest's own
// paging without leaving any trace in it.
inline ProcessNames resolve_process_names(const DiagnosticGuestMemory& memory, std::uint64_t teb,
                                          std::uint64_t address) {
  using namespace bugcheck_detail;
  using Layout = WindowsUserExceptionLayout;
  ProcessNames out;
  const auto pointer = [&](std::uint64_t at) -> std::optional<std::uint64_t> {
    std::array<std::uint8_t, 8> raw{};
    if (!at || kernel_address(at) || at > UINT64_MAX - raw.size() ||
        !memory.read(at, raw.data(), raw.size()).success) return std::nullopt;
    return le(raw.data(), 8);
  };
  // UNICODE_STRING: Length, MaximumLength, Buffer. Keep the last characters,
  // which hold the file name, as printable ASCII.
  const auto text = [&](std::uint64_t string) -> std::string {
    std::array<std::uint8_t, 16> raw{};
    if (!string || string > UINT64_MAX - raw.size() || !memory.read(string, raw.data(), raw.size()).success) return {};
    auto bytes = static_cast<std::size_t>(le(raw.data(), 2)) & ~std::size_t{1};
    auto buffer = le(raw.data() + 8, 8);
    constexpr std::size_t limit = 96;
    if (bytes > limit) { buffer += bytes - limit; bytes = limit; }
    std::array<std::uint8_t, limit> wide{};
    if (!bytes || !buffer || kernel_address(buffer) || !memory.read(buffer, wide.data(), bytes).success) return {};
    std::string result;
    for (std::size_t i = 0; i < bytes; i += 2) {
      const auto unit = static_cast<unsigned>(le(wide.data() + i, 2));
      result.push_back(unit >= 32 && unit < 127 ? static_cast<char>(unit) : '?');
    }
    return result;
  };
  const auto peb = pointer(teb ? teb + Layout::teb_peb : 0);
  if (!peb || !*peb) return out;
  if (const auto parameters = pointer(*peb + Layout::peb_parameters); parameters && *parameters)
    out.image = text(*parameters + Layout::parameters_image_path);
  const auto ldr = pointer(*peb + Layout::peb_ldr);
  if (!ldr || !*ldr) return out;
  const auto head = *ldr + Layout::ldr_load_order;
  auto entry = pointer(head);
  for (unsigned visited = 0; entry && *entry && *entry != head && visited < 512; ++visited) {
    std::array<std::uint8_t, 0x48> fields{};
    if (kernel_address(*entry) || !memory.read(*entry, fields.data(), fields.size()).success) break;
    const auto base = le(fields.data() + Layout::entry_base, 8);
    const auto size = static_cast<std::uint32_t>(le(fields.data() + Layout::entry_size, 4));
    if (base && address >= base && address - base < size) {
      out.module_base = base;
      out.module_size = size;
      out.module = text(*entry + Layout::entry_name);
      break;
    }
    entry = le(fields.data(), 8);
  }
  return out;
}

}  // namespace windows_user_detail

struct WindowsUserException {
  std::uint64_t sequence = 0, monotonic_ns = 0, processor_instructions = 0;
  unsigned processor = 0;
  std::uint64_t cr3 = 0, frame = 0, teb = 0;
  bool record_read = false, context_read = false, code_read = false;
  std::uint32_t code = 0, flags = 0, parameters = 0;
  std::uint64_t address = 0;   // ExceptionAddress of the record.
  std::uint64_t location = 0;  // That address, or CONTEXT.Rip when the record could not be read.
  std::array<std::uint64_t, 4> information{};
  // CONTEXT order: rax rcx rdx rbx rsp rbp rsi rdi r8..r15.
  std::array<std::uint64_t, 16> registers{};
  std::uint64_t rip = 0;
  std::uint32_t eflags = 0;
  std::uint16_t cs = 0;
  std::array<std::uint8_t, 32> instruction{};
  std::uint64_t module_base = 0;
  std::uint32_t module_size = 0;
  std::string module, image;
};

// Read by the processor that just entered the dispatcher. The caller is that
// processor's own thread, inside its step and holding the machine; all reads
// are observational and leave no trace in the guest or in any cache.
inline WindowsUserException capture_windows_user_exception(const cosmic_pc::Cpu& cpu, unsigned processor,
                                                           bool names = true) {
  using namespace bugcheck_detail;
  using Layout = WindowsUserExceptionLayout;
  WindowsUserException out;
  out.monotonic_ns = monotonic_ns();
  out.processor_instructions = cpu.instructions;
  out.processor = processor;
  out.cr3 = cpu.cr3;
  out.frame = cpu.regs[cosmic_pc::Cpu::ESP];
  out.teb = cpu.gs_base;
  const DiagnosticGuestMemory memory(cpu);
  if (out.frame > UINT64_MAX - (Layout::record_offset + Layout::record_bytes)) return out;

  std::array<std::uint8_t, 0x40> record{};
  if (memory.read(out.frame + Layout::record_offset, record.data(), record.size()).success) {
    out.record_read = true;
    out.code = static_cast<std::uint32_t>(le(record.data(), 4));
    out.flags = static_cast<std::uint32_t>(le(record.data() + 4, 4));
    out.address = le(record.data() + 0x10, 8);
    out.parameters = static_cast<std::uint32_t>(le(record.data() + 0x18, 4));
    for (unsigned i = 0; i < out.information.size(); ++i)
      out.information[i] = le(record.data() + 0x20 + i * 8, 8);
  }
  std::array<std::uint8_t, 0x100> context{};
  if (memory.read(out.frame, context.data(), context.size()).success) {
    out.context_read = true;
    out.cs = static_cast<std::uint16_t>(le(context.data() + Layout::context_segcs, 2));
    out.eflags = static_cast<std::uint32_t>(le(context.data() + Layout::context_eflags, 4));
    for (unsigned i = 0; i < out.registers.size(); ++i)
      out.registers[i] = le(context.data() + Layout::context_rax + i * 8, 8);
    out.rip = le(context.data() + Layout::context_rip, 8);
  }
  // The instruction at the address of the exception. For a fault on the
  // fetch itself the page is absent and this stays unread.
  const auto where = out.location = out.record_read ? out.address : out.rip;
  if ((out.record_read || out.context_read) && where <= UINT64_MAX - out.instruction.size())
    out.code_read = memory.read(where, out.instruction.data(), out.instruction.size()).success;

  // The loader walk is the costly part; a process that throws without end
  // keeps its codes, addresses and registers but not its names. An error
  // that ends programs always gets them: it is the one worth reading.
  if (!names && !(out.record_read && windows_severe_exception(out.code))) return out;
  auto resolved = windows_user_detail::resolve_process_names(memory, out.teb, where);
  out.module_base = resolved.module_base;
  out.module_size = resolved.module_size;
  out.module = std::move(resolved.module);
  out.image = std::move(resolved.image);
  return out;
}

// The first exceptions of a session and the most recent ones, with a count per
// code for everything in between. Severe ones (windows_severe_exception) are
// also kept apart, the first and the latest, so that thousands of handled C++
// exceptions after an access violation cannot push it out of the report.
// Written by processor threads, read by the session owner.
class WindowsUserExceptionLog {
 public:
  static constexpr std::size_t kFirst = 24, kLast = 40, kCodes = 24;
  static constexpr std::size_t kSevereFirst = 16, kSevereLast = 16;
  // Events that get their module and image resolved. Severe ones always do.
  static constexpr std::uint64_t kNamedEvents = 512;

  void record(WindowsUserException event) {
    const std::lock_guard<std::mutex> lock(mutex_);
    event.sequence = ++total_;
    auto code = codes_.begin();
    while (code != codes_.end() && code->count && code->code != event.code) ++code;
    if (code == codes_.end()) ++other_codes_;
    else { code->code = event.code; ++code->count; }
    if (event.record_read && windows_severe_exception(event.code)) {
      ++severe_total_;
      if (severe_first_.size() < kSevereFirst) severe_first_.push_back(event);
      else if (severe_last_.size() < kSevereLast) severe_last_.push_back(event);
      else { severe_last_[severe_next_] = event; severe_next_ = (severe_next_ + 1) % kSevereLast; }
    }
    if (first_.size() < kFirst) first_.push_back(std::move(event));
    else {
      if (last_.size() < kLast) last_.push_back(std::move(event));
      else { last_[next_] = std::move(event); next_ = (next_ + 1) % kLast; }
    }
  }
  void note_watch(std::uint64_t rip, bool resolved) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (rip != watch_rip_) ++watch_changes_;
    watch_rip_ = rip;
    resolved_ = resolved;
  }
  void note_hook_failure() noexcept { hook_failures_.fetch_add(1, std::memory_order_relaxed); }
  void reset() {
    const std::lock_guard<std::mutex> lock(mutex_);
    first_.clear(); last_.clear(); next_ = 0; total_ = other_codes_ = 0; codes_ = {};
    severe_first_.clear(); severe_last_.clear(); severe_next_ = 0; severe_total_ = 0;
    watch_rip_ = 0; resolved_ = false; watch_changes_ = 0;
  }
  std::uint64_t total() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return total_;
  }
  std::vector<WindowsUserException> events() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto all = first_;
    for (std::size_t i = 0; i < last_.size(); ++i)
      all.push_back(last_[last_.size() < kLast ? i : (next_ + i) % kLast]);
    return all;
  }
  std::uint64_t severe_total() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return severe_total_;
  }
  std::vector<WindowsUserException> severe_events() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto all = severe_first_;
    for (std::size_t i = 0; i < severe_last_.size(); ++i)
      all.push_back(severe_last_[severe_last_.size() < kSevereLast ? i : (severe_next_ + i) % kSevereLast]);
    return all;
  }

  void write_json(std::ostream& out) const {
    using namespace bugcheck_detail;
    const std::lock_guard<std::mutex> lock(mutex_);
    out << "{\"source\":\"return_to_KiUserExceptionDispatcher\",\"dispatcher_resolved\":"
        << (resolved_ ? "true" : "false") << ",\"dispatcher\":";
    hex(out, watch_rip_);
    out << ",\"dispatcher_changes\":" << watch_changes_ << ",\"observer_failures\":"
        << hook_failures_.load(std::memory_order_relaxed) << ",\"total\":";
    decimal_string(out, total_);
    out << ",\"kept_first\":" << first_.size() << ",\"kept_last\":" << last_.size() << ",\"by_code\":[";
    bool separator = false;
    for (const auto& code : codes_) {
      if (!code.count) continue;
      if (separator) out << ',';
      separator = true;
      out << "{\"code\":";
      hex(out, code.code, 8);
      out << ",\"count\":";
      decimal_string(out, code.count);
      out << '}';
    }
    out << "],\"other_codes\":";
    decimal_string(out, other_codes_);
    out << ",\"events\":[";
    separator = false;
    const auto event = [&](const WindowsUserException& e) {
      if (separator) out << ',';
      separator = true;
      out << "{\"sequence\":";
      decimal_string(out, e.sequence);
      out << ",\"monotonic_ns\":";
      decimal_string(out, e.monotonic_ns);
      out << ",\"processor\":" << e.processor << ",\"processor_instructions\":";
      decimal_string(out, e.processor_instructions);
      out << ",\"cr3\":";
      hex(out, e.cr3);
      out << ",\"teb\":";
      hex(out, e.teb);
      out << ",\"image\":";
      quoted(out, e.image);
      out << ",\"record_read\":" << (e.record_read ? "true" : "false") << ",\"code\":";
      hex(out, e.code, 8);
      out << ",\"flags\":";
      hex(out, e.flags, 8);
      out << ",\"address\":";
      hex(out, e.address);
      out << ",\"parameters\":" << e.parameters << ",\"information\":[";
      for (unsigned i = 0; i < e.information.size(); ++i) {
        if (i) out << ',';
        hex(out, e.information[i]);
      }
      out << "],\"module\":";
      quoted(out, e.module);
      out << ",\"module_base\":";
      hex(out, e.module_base);
      out << ",\"module_offset\":";
      hex(out, e.module_base ? e.location - e.module_base : 0);
      out << ",\"instruction_read\":" << (e.code_read ? "true" : "false") << ",\"instruction\":";
      bytes_hex(out, e.instruction.data(), e.code_read ? e.instruction.size() : 0);
      out << ",\"context_read\":" << (e.context_read ? "true" : "false") << ",\"rip\":";
      hex(out, e.rip);
      out << ",\"cs\":" << e.cs << ",\"eflags\":";
      hex(out, e.eflags, 8);
      out << ",\"registers\":[";
      for (unsigned i = 0; i < e.registers.size(); ++i) {
        if (i) out << ',';
        hex(out, e.registers[i]);
      }
      out << "]}";
    };
    for (const auto& e : first_) event(e);
    for (std::size_t i = 0; i < last_.size(); ++i)
      event(last_[last_.size() < kLast ? i : (next_ + i) % kLast]);
    out << "],\"severe_total\":";
    decimal_string(out, severe_total_);
    out << ",\"severe\":[";
    separator = false;
    for (const auto& e : severe_first_) event(e);
    for (std::size_t i = 0; i < severe_last_.size(); ++i)
      event(severe_last_[severe_last_.size() < kSevereLast ? i : (severe_next_ + i) % kSevereLast]);
    out << "]}";
  }

 private:
  struct Code { std::uint32_t code = 0; std::uint64_t count = 0; };
  mutable std::mutex mutex_;
  std::vector<WindowsUserException> first_, last_, severe_first_, severe_last_;
  std::size_t next_ = 0, severe_next_ = 0;
  std::uint64_t total_ = 0, other_codes_ = 0, watch_rip_ = 0, watch_changes_ = 0, severe_total_ = 0;
  std::array<Code, kCodes> codes_{};
  bool resolved_ = false;
  std::atomic<std::uint64_t> hook_failures_{0};
};

// A system call that hands STATUS_ACCESS_VIOLATION back to ring 3. The kernel
// could not read or write a buffer of the caller and returned the status
// instead of raising it, so nothing reaches KiUserExceptionDispatcher; an
// installer that reports that code may have got it this way. Read when SYSRET
// retires from ring 0 with the status in EAX, on that processor's thread.
struct WindowsServiceFailure {
  std::uint64_t sequence = 0, monotonic_ns = 0, processor_instructions = 0;
  unsigned processor = 0;
  std::uint32_t status = 0;
  std::uint64_t cr3 = 0, teb = 0, rip = 0, rsp = 0;
  // From the ntdll stub that ends at `rip` (MOV R10,RCX; MOV EAX,imm32; ...
  // SYSCALL); -1 when the bytes there are not such a stub.
  std::int64_t service = -1;
  bool stub_read = false, stack_read = false;
  std::array<std::uint8_t, 24> stub{};    // the bytes before `rip`
  std::array<std::uint8_t, 64> stack{};   // from `rsp`
  std::uint64_t caller = 0;               // [RSP]: where the stub returns
  // rax rcx rdx rbx rsp rbp rsi rdi r8..r15 as SYSRET left them.
  std::array<std::uint64_t, 16> registers{};
  std::uint64_t module_base = 0;
  std::uint32_t module_size = 0;
  std::string module, image;  // the module holding `caller`, and the process
  // The page faults this processor raised just before: the kernel's failed
  // access to the caller's buffer is normally the last of them.
  std::uint64_t page_faults = 0;
  std::vector<cosmic_pc::Cpu::RaisedPageFault> recent_page_faults;
};

inline WindowsServiceFailure capture_windows_service_failure(const cosmic_pc::Cpu& cpu, unsigned processor,
                                                             bool names = true) {
  using namespace bugcheck_detail;
  WindowsServiceFailure out;
  out.monotonic_ns = monotonic_ns();
  out.processor_instructions = cpu.instructions;
  out.processor = processor;
  out.status = static_cast<std::uint32_t>(cpu.regs[cosmic_pc::Cpu::EAX]);
  out.cr3 = cpu.cr3;
  out.teb = cpu.gs_base;
  out.rip = cpu.eip;
  out.rsp = cpu.regs[cosmic_pc::Cpu::ESP];
  for (unsigned i = 0; i < out.registers.size(); ++i) out.registers[i] = cpu.regs[i];
  out.page_faults = cpu.raised_page_faults();
  out.recent_page_faults = cpu.recent_page_faults();
  const DiagnosticGuestMemory memory(cpu);
  if (out.rip >= out.stub.size() && !kernel_address(out.rip))
    out.stub_read = memory.read(out.rip - out.stub.size(), out.stub.data(), out.stub.size()).success;
  if (out.stub_read && out.stub[22] == 0x0f && out.stub[23] == 0x05) {
    for (unsigned i = 0; i + 8 <= 22; ++i)
      if (out.stub[i] == 0x4c && out.stub[i + 1] == 0x8b && out.stub[i + 2] == 0xd1 && out.stub[i + 3] == 0xb8)
        out.service = static_cast<std::int64_t>(le(out.stub.data() + i + 4, 4));
  }
  if (!kernel_address(out.rsp) && out.rsp <= UINT64_MAX - out.stack.size())
    out.stack_read = memory.read(out.rsp, out.stack.data(), out.stack.size()).success;
  if (out.stack_read) out.caller = le(out.stack.data(), 8);
  if (!names) return out;
  auto resolved = windows_user_detail::resolve_process_names(memory, out.teb, out.caller);
  out.module_base = resolved.module_base;
  out.module_size = resolved.module_size;
  out.module = std::move(resolved.module);
  out.image = std::move(resolved.image);
  return out;
}

class WindowsServiceFailureLog {
 public:
  static constexpr std::size_t kFirst = 16, kLast = 16, kServices = 24;
  static constexpr std::uint64_t kNamedEvents = 256;

  void record(WindowsServiceFailure event) {
    const std::lock_guard<std::mutex> lock(mutex_);
    event.sequence = ++total_;
    auto service = services_.begin();
    while (service != services_.end() && service->count && service->service != event.service) ++service;
    if (service == services_.end()) ++other_services_;
    else { service->service = event.service; ++service->count; }
    if (first_.size() < kFirst) first_.push_back(std::move(event));
    else if (last_.size() < kLast) last_.push_back(std::move(event));
    else { last_[next_] = std::move(event); next_ = (next_ + 1) % kLast; }
  }
  void note_hook_failure() noexcept { hook_failures_.fetch_add(1, std::memory_order_relaxed); }
  std::uint64_t total() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return total_;
  }
  std::vector<WindowsServiceFailure> events() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto all = first_;
    for (std::size_t i = 0; i < last_.size(); ++i)
      all.push_back(last_[last_.size() < kLast ? i : (next_ + i) % kLast]);
    return all;
  }

  void write_json(std::ostream& out, std::uint32_t watched) const {
    using namespace bugcheck_detail;
    const std::lock_guard<std::mutex> lock(mutex_);
    out << "{\"source\":\"sysret_status\",\"status\":";
    hex(out, watched, 8);
    out << ",\"observer_failures\":" << hook_failures_.load(std::memory_order_relaxed) << ",\"total\":";
    decimal_string(out, total_);
    out << ",\"by_service\":[";
    bool separator = false;
    for (const auto& service : services_) {
      if (!service.count) continue;
      if (separator) out << ',';
      separator = true;
      out << "{\"service\":" << service.service << ",\"count\":";
      decimal_string(out, service.count);
      out << '}';
    }
    out << "],\"other_services\":";
    decimal_string(out, other_services_);
    out << ",\"events\":[";
    separator = false;
    const auto event = [&](const WindowsServiceFailure& e) {
      if (separator) out << ',';
      separator = true;
      out << "{\"sequence\":";
      decimal_string(out, e.sequence);
      out << ",\"monotonic_ns\":";
      decimal_string(out, e.monotonic_ns);
      out << ",\"processor\":" << e.processor << ",\"processor_instructions\":";
      decimal_string(out, e.processor_instructions);
      out << ",\"status\":";
      hex(out, e.status, 8);
      out << ",\"service\":" << e.service << ",\"cr3\":";
      hex(out, e.cr3);
      out << ",\"teb\":";
      hex(out, e.teb);
      out << ",\"image\":";
      quoted(out, e.image);
      out << ",\"rip\":";
      hex(out, e.rip);
      out << ",\"stub_read\":" << (e.stub_read ? "true" : "false") << ",\"stub\":";
      bytes_hex(out, e.stub.data(), e.stub_read ? e.stub.size() : 0);
      out << ",\"rsp\":";
      hex(out, e.rsp);
      out << ",\"caller\":";
      hex(out, e.caller);
      out << ",\"module\":";
      quoted(out, e.module);
      out << ",\"module_base\":";
      hex(out, e.module_base);
      out << ",\"module_offset\":";
      hex(out, e.module_base ? e.caller - e.module_base : 0);
      out << ",\"stack_read\":" << (e.stack_read ? "true" : "false") << ",\"stack\":";
      bytes_hex(out, e.stack.data(), e.stack_read ? e.stack.size() : 0);
      out << ",\"registers\":[";
      for (unsigned i = 0; i < e.registers.size(); ++i) {
        if (i) out << ',';
        hex(out, e.registers[i]);
      }
      out << "],\"page_faults\":";
      decimal_string(out, e.page_faults);
      out << ",\"recent_page_faults\":[";
      for (std::size_t i = 0; i < e.recent_page_faults.size(); ++i) {
        const auto& fault = e.recent_page_faults[i];
        out << (i ? "," : "") << "{\"rip\":";
        hex(out, fault.rip);
        out << ",\"cs\":" << fault.cs << ",\"address\":";
        hex(out, fault.address);
        out << ",\"error\":";
        hex(out, fault.error, 8);
        out << ",\"cr3\":";
        hex(out, fault.cr3);
        out << ",\"instructions\":";
        decimal_string(out, fault.instructions);
        out << '}';
      }
      out << "]}";
    };
    for (const auto& e : first_) event(e);
    for (std::size_t i = 0; i < last_.size(); ++i)
      event(last_[last_.size() < kLast ? i : (next_ + i) % kLast]);
    out << "]}";
  }

 private:
  struct Service { std::int64_t service = 0; std::uint64_t count = 0; };
  mutable std::mutex mutex_;
  std::vector<WindowsServiceFailure> first_, last_;
  std::size_t next_ = 0;
  std::uint64_t total_ = 0, other_services_ = 0;
  std::array<Service, kServices> services_{};
  std::atomic<std::uint64_t> hook_failures_{0};
};

// The dispatcher address for this boot, or zero. The kernel stores it once
// ntdll is mapped; it is a ring-3 address and the same in every process.
inline std::uint64_t resolve_windows_user_exception_dispatcher(const cosmic_pc::Cpu& cpu,
                                                               const WindowsBugcheckCapture& identity) {
  using namespace bugcheck_detail;
  if (!identity.identity_verified || !kernel_address(identity.kernel_base) || (identity.kernel_base & 0xffff) ||
      identity.kernel_base > UINT64_MAX - kBugcheck2965Profile.image_size) return 0;
  const DiagnosticGuestMemory memory(cpu);
  std::array<std::uint8_t, 8> raw{};
  if (!memory.read(identity.kernel_base + WindowsUserExceptionLayout::dispatcher_pointer_rva,
                   raw.data(), raw.size()).success) return 0;
  const auto dispatcher = le(raw.data(), 8);
  return dispatcher >= 0x10000 && dispatcher < 0x00007fffffff0000ULL ? dispatcher : 0;
}

} // namespace reverse_windows
