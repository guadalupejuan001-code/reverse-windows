#include "windows_user_exceptions.hpp"
#include "pc_machine.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// A guest that returns from ring 0 to ring 3 the way Windows enters
// ntdll!KiUserExceptionDispatcher: IRETQ onto an address, with RSP at a
// CONTEXT followed by the EXCEPTION_RECORD, and the TEB in GS.
namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using reverse_windows::WindowsUserException;
using reverse_windows::WindowsUserExceptionLog;
using Layout = reverse_windows::WindowsUserExceptionLayout;

constexpr std::uint64_t dispatcher = 0xa100, frame = 0x1a0000, teb = 0x120000, peb = 0x121000;
constexpr std::uint64_t ldr = 0x122000, parameters = 0x123000, strings = 0x124000;
constexpr std::uint64_t first_entry = 0x125000, second_entry = 0x126000;
constexpr std::uint64_t module_base = 0xb0000, fault_address = 0xb1234;
constexpr std::uint32_t module_size = 0x10000;
constexpr std::array<std::uint8_t, 8> fault_bytes{0xf3, 0x4c, 0x0f, 0xbc, 0xc8, 0x41, 0x8b, 0x04};

void require(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

void boot_x64(PcMachine& pc) {
  pc.boot_long_mode_demo();
  for (unsigned step = 0; step < 5000 && !pc.cpu.is_long_mode(); ++step)
    require(pc.cpu.step() != StepResult::Faulted, "x64 firmware fixture faulted");
  require(pc.cpu.is_long_mode() && pc.cpu.cpl() == 0 && pc.cpu.cr3 == 0x1000, "x64 fixture did not reach long mode");
  // The first 2 MiB, identity mapped and reachable from ring 3.
  pc.cpu.write64(0x1000, 0x2007);
  pc.cpu.write64(0x2000, 0x3007);
  pc.cpu.write64(0x3000, 0x87);
}

void unicode(Cpu& cpu, std::uint64_t descriptor, std::uint64_t buffer, std::u16string_view value) {
  for (std::size_t i = 0; i < value.size(); ++i) cpu.write16(buffer + i * 2, value[i]);
  cpu.write16(descriptor, static_cast<std::uint16_t>(value.size() * 2));
  cpu.write16(descriptor + 2, static_cast<std::uint16_t>(value.size() * 2 + 2));
  cpu.write64(descriptor + 8, buffer);
}

// The frame is written with the offsets of winnt.h's AMD64 CONTEXT and of the
// kernel that builds it, spelled out here: a slip in the reader's own table
// must not be able to agree with itself.
void build_exception(Cpu& cpu, std::uint32_t code) {
  for (unsigned i = 0; i < 16; ++i) cpu.write64(frame + 0x78 + i * 8, 0x1111111111111111ULL * (i + 1)); // Rax..R15
  cpu.write16(frame + 0x38, 0x33);       // SegCs
  cpu.write32(frame + 0x44, 0x10246);    // EFlags
  cpu.write64(frame + 0xf8, fault_address); // Rip
  const auto record = frame + 0x4d0 + 0x20;  // CONTEXT, CONTEXT_EX, then the record
  cpu.write32(record, code);
  cpu.write32(record + 4, 0);
  cpu.write64(record + 8, 0);
  cpu.write64(record + 0x10, fault_address);
  cpu.write32(record + 0x18, 2);
  cpu.write64(record + 0x20, 1);               // Write access.
  cpu.write64(record + 0x28, 0xdeadbeef00ULL); // The address it could not write.
  cpu.memory.write_block(fault_address, fault_bytes.data(), fault_bytes.size());

  cpu.gs_base = teb;
  cpu.write64(teb + 0x60, peb);          // TEB.ProcessEnvironmentBlock
  cpu.write64(peb + 0x18, ldr);          // PEB.Ldr
  cpu.write64(peb + 0x20, parameters);   // PEB.ProcessParameters
  unicode(cpu, parameters + 0x60, strings, u"X:\\sources\\setup.exe"); // ImagePathName
  const auto head = ldr + 0x10;          // PEB_LDR_DATA.InLoadOrderModuleList
  cpu.write64(head, first_entry);
  cpu.write64(first_entry, second_entry);
  cpu.write64(first_entry + 0x30, 0x50000);  // LDR_DATA_TABLE_ENTRY.DllBase
  cpu.write32(first_entry + 0x40, 0x1000);   // SizeOfImage
  unicode(cpu, first_entry + 0x58, strings + 0x100, u"ntdll.dll"); // BaseDllName
  cpu.write64(second_entry, head);
  cpu.write64(second_entry + 0x30, module_base);
  cpu.write32(second_entry + 0x40, module_size);
  unicode(cpu, second_entry + 0x58, strings + 0x200, u"wimgapi.dll");
}

// Ring 0 returns to ring 3 at `target` with RSP at the frame.
void return_to_user(Cpu& cpu, std::uint32_t target) {
  cpu.gdtr = {0x2f, 0x14000};
  cpu.write64(0x14018, 0x00af9b000000ffffULL);
  cpu.write64(0x14020, 0x00affb000000ffffULL);
  cpu.write64(0x14028, 0x00cff3000000ffffULL);
  const std::array<std::uint8_t, 18> program{
      0x6a, 0x2b,                                              // User SS
      0x68, 0x00, 0x00, 0x1a, 0x00,                            // User RSP: the frame
      0x6a, 0x02,                                              // RFLAGS
      0x6a, 0x23,                                              // User CS
      0x68, std::uint8_t(target), std::uint8_t(target >> 8), std::uint8_t(target >> 16), std::uint8_t(target >> 24),
      0x48, 0xcf};                                             // IRETQ
  cpu.memory.write_block(0xa000, program.data(), program.size());
  cpu.eip = 0xa000;
  for (unsigned step = 0; step < 6; ++step)
    require(cpu.step() == StepResult::Executed, "guest IRETQ sequence failed");
  require(cpu.is_long_mode() && cpu.cpl() == 3 && cpu.eip == target, "guest IRETQ did not enter ring 3");
}

struct Machine {
  PcMachine pc{4U << 20};
  WindowsUserExceptionLog log;
  unsigned calls = 0;
  explicit Machine(std::uint64_t watch, bool throwing = false) {
    boot_x64(pc);
    build_exception(pc.cpu, 0xc0000005U);
    pc.cpu.user_entry_watch_rip = watch;
    pc.cpu.user_entry_hook = [this, throwing](const Cpu& cpu) {
      ++calls;
      if (throwing) throw std::runtime_error("observer failure");
      log.record(reverse_windows::capture_windows_user_exception(cpu, 3));
    };
  }
};

void captures_the_exception_windows_dispatches() {
  Machine observed(dispatcher);
  return_to_user(observed.pc.cpu, dispatcher);
  require(observed.calls == 1 && observed.log.total() == 1, "the return to the dispatcher was not observed once");
  const auto events = observed.log.events();
  const auto& e = events.at(0);
  require(e.record_read && e.code == 0xc0000005U && e.address == fault_address && e.parameters == 2 &&
          e.information[0] == 1 && e.information[1] == 0xdeadbeef00ULL, "exception record was misread");
  require(e.context_read && e.rip == fault_address && e.cs == 0x33 && e.eflags == 0x10246 &&
          e.registers[0] == 0x1111111111111111ULL && e.registers[15] == 0x1111111111111111ULL * 16,
          "context was misread");
  require(e.code_read && std::equal(fault_bytes.begin(), fault_bytes.end(), e.instruction.begin()),
          "instruction bytes at the exception address were not captured");
  require(e.module == "wimgapi.dll" && e.module_base == module_base && e.module_size == module_size &&
          e.image == "X:\\sources\\setup.exe" && e.processor == 3 && e.cr3 == 0x1000 && e.teb == teb &&
          e.frame == frame, "module, image or identity was misread");
  std::ostringstream json;
  observed.log.write_json(json);
  const auto text = json.str();
  for (const char* expected : {"\"total\":\"1\"", "\"code\":\"0xc0000005\"", "\"module\":\"wimgapi.dll\"",
                               "\"module_offset\":\"0x0000000000001234\"", "\"image\":\"X:\\\\sources\\\\setup.exe\"",
                               "\"instruction\":\"f34c0fbcc8418b04", "\"by_code\":[{\"code\":\"0xc0000005\",\"count\":\"1\"}]"})
    require(text.find(expected) != std::string::npos, std::string("report lacks ") + expected + ": " + text);

  // The observation is invisible to the guest: same state as a machine with
  // no observer, including the accessed and dirty bits of its page tables.
  Machine plain(0);
  return_to_user(plain.pc.cpu, dispatcher);
  require(plain.calls == 0, "a zero address still observed");
  const auto& a = observed.pc.cpu;
  const auto& b = plain.pc.cpu;
  require(a.instructions == b.instructions && a.eip == b.eip && a.eflags == b.eflags && a.cr2 == b.cr2 &&
          a.regs == b.regs && a.gs_base == b.gs_base, "observing changed the processor");
  for (const std::uint64_t entry : {0x1000ULL, 0x2000ULL, 0x3000ULL}) {
    std::array<std::uint8_t, 8> with{}, without{};
    require(a.diagnostic_read_physical(entry, with.data(), with.size()) == cosmic_pc::DiagnosticReadStatus::Ok &&
            b.diagnostic_read_physical(entry, without.data(), without.size()) == cosmic_pc::DiagnosticReadStatus::Ok &&
            with == without, "observing changed a page-table entry");
  }

  // An observer that fails does not reach the guest either.
  Machine failing(dispatcher, true);
  return_to_user(failing.pc.cpu, dispatcher);
  require(failing.calls == 1 && !failing.pc.cpu.fault && failing.pc.cpu.instructions == b.instructions &&
          failing.pc.cpu.regs == b.regs, "a failing observer disturbed the guest");
}

void ignores_other_entries() {
  // A return to ring 3 somewhere else.
  Machine elsewhere(dispatcher);
  return_to_user(elsewhere.pc.cpu, 0xa200);
  require(elsewhere.calls == 0, "a return to another address was observed");
  // Ring 3 reaching the address on its own: a jump, not a return from ring 0.
  auto& cpu = elsewhere.pc.cpu;
  const std::array<std::uint8_t, 5> jump{0xe9, 0xfb, 0xfe, 0xff, 0xff}; // jmp 0xa100 from 0xa200
  cpu.memory.write_block(0xa200, jump.data(), jump.size());
  require(cpu.step() == StepResult::Executed && cpu.eip == dispatcher && cpu.cpl() == 3, "user jump failed");
  require(elsewhere.calls == 0, "a jump inside ring 3 was taken for a kernel return");
}

void unreadable_frames_are_reported_as_such() {
  Machine machine(dispatcher);
  auto& cpu = machine.pc.cpu;
  cpu.gs_base = 0;
  // A second 2 MiB region that is not mapped: the frame cannot be read.
  cpu.regs[Cpu::ESP] = 0x40000000;
  const auto event = reverse_windows::capture_windows_user_exception(cpu, 0);
  require(!event.record_read && !event.context_read && !event.code_read && event.module.empty() &&
          event.image.empty() && !cpu.fault, "an unmapped frame was reported as read");
}

void log_keeps_the_first_and_the_latest() {
  WindowsUserExceptionLog log;
  for (std::uint32_t i = 1; i <= 100; ++i) {
    WindowsUserException event;
    event.code = i % 3 ? 0xe06d7363U : 0xc0000005U;
    event.address = i;
    log.record(event);
  }
  const auto events = log.events();
  require(log.total() == 100 && events.size() == WindowsUserExceptionLog::kFirst + WindowsUserExceptionLog::kLast,
          "log size");
  for (std::size_t i = 0; i < WindowsUserExceptionLog::kFirst; ++i)
    require(events[i].sequence == i + 1 && events[i].address == i + 1, "first events were not kept in order");
  for (std::size_t i = 0; i < WindowsUserExceptionLog::kLast; ++i)
    require(events[WindowsUserExceptionLog::kFirst + i].sequence == 100 - WindowsUserExceptionLog::kLast + 1 + i,
            "latest events were not kept in order");
  std::ostringstream json;
  log.write_json(json);
  require(json.str().find("{\"code\":\"0xe06d7363\",\"count\":\"67\"}") != std::string::npos &&
          json.str().find("{\"code\":\"0xc0000005\",\"count\":\"33\"}") != std::string::npos, "counts per code");
  log.reset();
  require(log.total() == 0 && log.events().empty(), "reset kept events");
}

void severe_exceptions_outlive_handled_ones() {
  // An access violation between thousands of handled C++ exceptions: the
  // first/latest windows lose it, the severe list must not.
  WindowsUserExceptionLog log;
  const auto add = [&](std::uint32_t code, std::uint64_t address) {
    WindowsUserException event;
    event.record_read = true;
    event.code = code;
    event.address = address;
    log.record(event);
  };
  for (unsigned i = 0; i < 30; ++i) add(0xe06d7363U, i);
  add(0xc0000005U, 0xabcdef);
  for (unsigned i = 0; i < 2000; ++i) add(0xe06d7363U, 0x1000 + i);
  for (const auto& e : log.events()) require(e.code != 0xc0000005U, "fixture: the general windows kept the error");
  const auto severe = log.severe_events();
  require(log.severe_total() == 1 && severe.size() == 1 && severe[0].code == 0xc0000005U &&
          severe[0].address == 0xabcdef && severe[0].sequence == 31, "the access violation was not kept apart");
  std::ostringstream json;
  log.write_json(json);
  require(json.str().find("\"severe_total\":\"1\",\"severe\":[{\"sequence\":\"31\"") != std::string::npos,
          "report lacks the severe list: " + json.str().substr(json.str().size() - 400));
  // Many severe ones keep the first and the latest, in order.
  for (unsigned i = 0; i < 100; ++i) add(i % 2 ? 0xc000001dU : 0x80000003U, i);
  const auto kept = log.severe_events();
  require(log.severe_total() == 101 &&
          kept.size() == WindowsUserExceptionLog::kSevereFirst + WindowsUserExceptionLog::kSevereLast &&
          kept.front().code == 0xc0000005U && kept.back().address == 99 &&
          kept[WindowsUserExceptionLog::kSevereFirst].address == 100 - WindowsUserExceptionLog::kSevereLast,
          "severe first/latest windows");
  require(reverse_windows::windows_severe_exception(0xc0000005U) &&
          reverse_windows::windows_severe_exception(0xc0000409U) &&
          reverse_windows::windows_severe_exception(0x80000003U) &&
          !reverse_windows::windows_severe_exception(0xe06d7363U) &&
          !reverse_windows::windows_severe_exception(0x406d1388U) &&
          !reverse_windows::windows_severe_exception(0x000006baU), "severity classification");
  log.reset();
  require(log.severe_total() == 0 && log.severe_events().empty(), "reset kept severe events");
}

void severe_exceptions_are_named_past_the_limit() {
  Machine machine(0);
  auto& cpu = machine.pc.cpu;
  cpu.regs[Cpu::ESP] = frame;
  // Past kNamedEvents the observer stops naming: but not for an error.
  const auto error = reverse_windows::capture_windows_user_exception(cpu, 0, false);
  require(error.code == 0xc0000005U && error.module == "wimgapi.dll" && error.image == "X:\\sources\\setup.exe",
          "an access violation past the naming limit lost its module");
  build_exception(cpu, 0xe06d7363U);
  const auto handled = reverse_windows::capture_windows_user_exception(cpu, 0, false);
  require(handled.code == 0xe06d7363U && handled.module.empty() && handled.image.empty(),
          "a handled exception past the naming limit was named");
}

// Ring 0 returns from a system call with SYSRETQ and `status` in EAX, to the
// SYSCALL of an ntdll-style stub for service 0x55 whose caller is in wimgapi.
constexpr std::uint64_t stub = 0xa400, user_stack = 0x1b0000, caller = module_base + 0x2345;
void return_status(Cpu& cpu, std::uint32_t status, bool iret = false) {
  const std::array<std::uint8_t, 24> bytes{0x4c, 0x8b, 0xd1, 0xb8, 0x55, 0x00, 0x00, 0x00, 0xf6, 0x04, 0x25, 0x08,
                                           0x03, 0xfe, 0x7f, 0x01, 0x75, 0x03, 0x0f, 0x05, 0xc3, 0xcd, 0x2e, 0xc3};
  cpu.memory.write_block(stub, bytes.data(), bytes.size());
  cpu.write64(user_stack, caller);
  cpu.efer |= 1U;  // SCE
  std::vector<std::uint8_t> program{
      0xb9, 0x81, 0x00, 0x00, 0xc0,  // mov ecx, STAR
      0xba, 0x10, 0x00, 0x23, 0x00,  // mov edx, 0x00230010
      0x31, 0xc0,                    // xor eax, eax
      0x0f, 0x30};                   // wrmsr
  const auto imm64 = [&](std::initializer_list<std::uint8_t> opcode, std::uint64_t value) {
    program.insert(program.end(), opcode);
    for (unsigned i = 0; i < 8; ++i) program.push_back(std::uint8_t(value >> (8 * i)));
  };
  imm64({0x48, 0xbc}, user_stack);   // mov rsp, user stack
  imm64({0x48, 0xb9}, stub + 20);    // mov rcx, the RET after SYSCALL
  program.insert(program.end(), {0x41, 0xbb, 0x02, 0x02, 0x00, 0x00});  // mov r11d, 0x202
  program.push_back(0xb8);
  for (unsigned i = 0; i < 4; ++i) program.push_back(std::uint8_t(status >> (8 * i)));  // mov eax, status
  unsigned steps = 9;
  if (iret) {
    cpu.gdtr = {0x2f, 0x14000};
    cpu.write64(0x14018, 0x00af9b000000ffffULL);
    cpu.write64(0x14020, 0x00affb000000ffffULL);
    cpu.write64(0x14028, 0x00cff3000000ffffULL);
    const std::uint32_t target = std::uint32_t(stub + 20);
    program.insert(program.end(), {0x6a, 0x2b, 0x68, 0x00, 0x00, 0x1b, 0x00, 0x6a, 0x02, 0x6a, 0x23, 0x68,
                                   std::uint8_t(target), std::uint8_t(target >> 8), std::uint8_t(target >> 16),
                                   std::uint8_t(target >> 24), 0x48, 0xcf});
    steps += 5;
  } else {
    program.insert(program.end(), {0x48, 0x0f, 0x07});  // sysretq
  }
  cpu.memory.write_block(0xa000, program.data(), program.size());
  cpu.eip = 0xa000;
  for (unsigned step = 0; step < steps; ++step) {
    const auto result = cpu.step();
    require(result == StepResult::Executed, "guest system-call return failed at step " + std::to_string(step) +
            " result " + std::to_string(int(result)) + (cpu.fault ? ": " + cpu.fault->describe() : std::string()));
  }
  require(cpu.cpl() == 3 && cpu.eip == stub + 20, "the guest did not return to the stub in ring 3");
}

struct StatusMachine {
  PcMachine pc{4U << 20};
  reverse_windows::WindowsServiceFailureLog log;
  unsigned calls = 0;
  StatusMachine() {
    boot_x64(pc);
    auto& cpu = pc.cpu;
    build_exception(cpu, 0xc0000005U);
    // A page fault before: the kernel's failed probe of a user buffer.
    const std::array<std::uint8_t, 8> load{0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x40};  // mov rax, [0x40000000]
    cpu.memory.write_block(0xa800, load.data(), load.size());
    cpu.eip = 0xa800;
    require(cpu.step() == StepResult::Faulted && cpu.raised_page_faults() == 1, "the probe page fault was not raised");
    cpu.fault.reset();
    cpu.user_status_watch = 0xc0000005U;
    cpu.user_status_hook = [this](const Cpu& observed) {
      ++calls;
      log.record(reverse_windows::capture_windows_service_failure(observed, 5));
    };
  }
};

void captures_system_calls_that_return_access_violation() {
  {
    StatusMachine success;
    return_status(success.pc.cpu, 0);
    require(success.calls == 0, "a successful system call was observed");
    StatusMachine interrupt;
    return_status(interrupt.pc.cpu, 0xc0000005U, true);
    require(interrupt.calls == 0, "an IRETQ carrying the status was taken for a system-call return");
  }
  StatusMachine machine;
  return_status(machine.pc.cpu, 0xc0000005U);
  auto& log = machine.log;
  require(machine.calls == 1 && log.total() == 1, "the failed system call was not observed once");
  const auto e = log.events().at(0);
  require(e.status == 0xc0000005U && e.service == 0x55 && e.rip == stub + 20 && e.rsp == user_stack &&
          e.caller == caller && e.module == "wimgapi.dll" && e.module_base == module_base &&
          e.image == "X:\\sources\\setup.exe" && e.processor == 5 && e.teb == teb && e.stub_read && e.stack_read,
          "service failure misread");
  require(e.page_faults == 1 && e.recent_page_faults.size() == 1 && e.recent_page_faults[0].rip == 0xa800 &&
          e.recent_page_faults[0].address == 0x40000000 && e.recent_page_faults[0].error == 0,
          "the page fault before the failure was not reported");
  std::ostringstream json;
  log.write_json(json, 0xc0000005U);
  const auto text = json.str();
  for (const char* expected : {"\"status\":\"0xc0000005\"", "\"total\":\"1\"",
                               "\"by_service\":[{\"service\":85,\"count\":\"1\"}]",
                               "\"module\":\"wimgapi.dll\"", "\"module_offset\":\"0x0000000000002345\"",
                               "\"stub\":\"000000004c8bd1b855000000f6", "\"recent_page_faults\":[{\"rip\":\"0x000000000000a800\""})
    require(text.find(expected) != std::string::npos, std::string("service report lacks ") + expected + ": " + text);
  // The observer leaves no trace: the same return without it ends identically.
  StatusMachine plain;
  plain.pc.cpu.user_status_watch = 0;
  return_status(plain.pc.cpu, 0xc0000005U);
  const auto& a = machine.pc.cpu;
  const auto& b = plain.pc.cpu;
  require(plain.calls == 0 && a.instructions == b.instructions && a.eip == b.eip && a.regs == b.regs &&
          a.eflags == b.eflags && a.cpl() == b.cpl(), "observing the status changed the processor");
}

void resolves_the_dispatcher_from_the_kernel() {
  PcMachine pc(4U << 20);
  boot_x64(pc);
  auto& cpu = pc.cpu;
  // Map the kernel image's 2 MiB that holds the pointer onto physical zero.
  constexpr std::uint64_t kernel = 0xfffff80000000000ULL, pdpt = 0x110000, directory = 0x111000;
  const auto slot = Layout::dispatcher_pointer_rva >> 21;
  cpu.write64(0x1000 + ((kernel >> 39) & 511) * 8, pdpt | 3);
  cpu.write64(pdpt + ((kernel >> 30) & 511) * 8, directory | 3);
  cpu.write64(directory + slot * 8, 0x83);
  const auto physical = Layout::dispatcher_pointer_rva & 0x1fffff;
  reverse_windows::WindowsBugcheckCapture identity;
  identity.kernel_base = kernel;
  cpu.write64(physical, 0x00007ffb12345670ULL);
  require(reverse_windows::resolve_windows_user_exception_dispatcher(cpu, identity) == 0,
          "an unverified kernel identity was trusted");
  identity.identity_verified = true;
  require(reverse_windows::resolve_windows_user_exception_dispatcher(cpu, identity) == 0x00007ffb12345670ULL,
          "the dispatcher pointer was not read");
  cpu.write64(physical, 0);
  require(reverse_windows::resolve_windows_user_exception_dispatcher(cpu, identity) == 0, "a null pointer resolved");
  cpu.write64(physical, 0xfffff80012345678ULL);
  require(reverse_windows::resolve_windows_user_exception_dispatcher(cpu, identity) == 0,
          "a kernel address was taken for the user dispatcher");
  cpu.write64(directory + slot * 8, 0);
  cpu.memory.invalidate_page_tables();
  require(reverse_windows::resolve_windows_user_exception_dispatcher(cpu, identity) == 0 && !cpu.fault,
          "an unmapped kernel page resolved or faulted the guest");
}
} // namespace

int main() {
  try {
    captures_the_exception_windows_dispatches();
    ignores_other_entries();
    unreadable_frames_are_reported_as_such();
    log_keeps_the_first_and_the_latest();
    severe_exceptions_outlive_handled_ones();
    severe_exceptions_are_named_past_the_limit();
    captures_system_calls_that_return_access_violation();
    resolves_the_dispatcher_from_the_kernel();
    std::cout << "WINDOWS_USER_EXCEPTIONS_PASS\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "WINDOWS_USER_EXCEPTIONS_FAIL " << error.what() << '\n';
    return 1;
  }
}
