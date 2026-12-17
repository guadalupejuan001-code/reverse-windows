#include "windows_boot_readiness.hpp"
#include "c06_motherboard.hpp"
#include "pc_machine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using reverse_windows::WindowsBootReadiness;

constexpr std::uint64_t shared_linear = 0x7ffe0000;
constexpr std::uint64_t shared_physical = 0x1d000;
constexpr std::uint64_t upper_directory = 0x1b000;
constexpr std::uint64_t upper_table = 0x1c000;
constexpr std::uint64_t pdpt_entry = 0x2000 + (shared_linear >> 30) * 8;
constexpr std::uint64_t directory_entry = upper_directory + ((shared_linear >> 21) & 511) * 8;
constexpr std::uint64_t leaf_entry = upper_table + ((shared_linear >> 12) & 511) * 8;
constexpr std::uint32_t version_flags = 0xf0000000;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void boot_x64(PcMachine& pc) {
  pc.boot_long_mode_demo();
  for (unsigned step = 0; step < 5000 && !pc.cpu.is_long_mode(); ++step)
    require(pc.cpu.step() != StepResult::Faulted, "x64 firmware fixture faulted");
  require(pc.cpu.is_long_mode() && pc.cpu.cpl() == 0 && pc.cpu.cr3 == 0x1000,
          "x64 firmware fixture must start at CPL0 with the expected page tables");
}

void enter_ring3(Cpu& cpu) {
  cpu.gdtr = {0x2f, 0x14000};
  cpu.write64(0x14018, 0x00af9b000000ffffULL);
  cpu.write64(0x14020, 0x00affb000000ffffULL);
  cpu.write64(0x14028, 0x00cff3000000ffffULL);
  constexpr std::array<std::uint8_t, 18> program{
      0x6a,0x2b,                       // User SS
      0x68,0x00,0x00,0x1a,0x00,        // User RSP
      0x6a,0x02,                       // RFLAGS
      0x6a,0x23,                       // User CS
      0x68,0x00,0xa1,0x00,0x00,        // User RIP
      0x48,0xcf};                      // IRETQ
  cpu.memory.write_block(0xa000, program.data(), program.size());
  cpu.eip = 0xa000;
  for (unsigned step = 0; step < 6; ++step)
    require(cpu.step() == StepResult::Executed, "guest IRETQ sequence failed");
  require(cpu.is_long_mode() && cpu.cpl() == 3 && cpu.eip == 0xa100,
          "guest IRETQ did not enter 64-bit userspace");
}

void write_windows_identity(Cpu& cpu, std::u16string_view root, std::uint32_t build,
                            std::uint32_t major = 10, std::uint32_t minor = 0) {
  for (std::size_t index = 0; index < root.size(); ++index)
    cpu.write16(shared_physical + 0x30 + index * 2, root[index]);
  cpu.write16(shared_physical + 0x30 + root.size() * 2, 0);
  cpu.write32(shared_physical + 0x260, build);
  cpu.write32(shared_physical + 0x26c, major);
  cpu.write32(shared_physical + 0x270, minor);
}

void readiness_requires_observed_windows_userspace() {
  PcMachine pc(4U << 20);
  auto& cpu = pc.cpu;
  WindowsBootReadiness readiness;
  require(!readiness.ready(), "blank machine claimed Windows readiness");
  require(pc.json().find("\"windows_ready\":false") != std::string::npos,
          "standalone machine diagnostics changed their default");
  boot_x64(pc);
  cpu.write64(0x1000, 0x2007);
  cpu.write64(0x2000, 0x3007);
  cpu.write64(0x3000, 0x87);
  cpu.write64(pdpt_entry, upper_directory | 7);
  cpu.write64(directory_entry, upper_table | 7);
  cpu.write64(leaf_entry, shared_physical | 5); // Present, user-readable, read-only.
  write_windows_identity(cpu, u"X:\\Windows", version_flags | 19045);
  require(!readiness.identify(cpu), "kernel mode claimed Windows readiness");
  enter_ring3(cpu);

  const std::atomic<bool> enabled{true};
  cpu.configure_user_execution_probe(&WindowsBootReadiness::identify,&enabled);
  cpu.prepare_user_execution_probe();
  require(!readiness.publish(cpu.user_execution(),0,0), "no retired work claimed Windows readiness");

  cpu.write64(leaf_entry, 0);
  cpu.cr2 = 0x12345678;
  require(!readiness.identify(cpu) && !cpu.fault && cpu.cr2 == 0x12345678,
          "diagnostic faulted the guest or accepted an unmapped page");
  cpu.write64(leaf_entry, shared_physical | 1);
  require(!readiness.identify(cpu), "accepted Windows data inaccessible to CPL3");
  cpu.write64(leaf_entry, shared_physical | 5);

  write_windows_identity(cpu, u"X:\\", 19045);
  require(!readiness.identify(cpu), "accepted an incomplete system-root path");
  write_windows_identity(cpu, u"X:\\Windows", 19046);
  require(!readiness.identify(cpu), "accepted an unsupported Windows build");
  write_windows_identity(cpu, u"X:\\Windows", 19045, 6, 3);
  require(!readiness.identify(cpu), "accepted a non-Windows-10 version");

  write_windows_identity(cpu, u"X:\\Windows", version_flags | 19045);
  cpu.halted = true;
  require(!readiness.identify(cpu), "accepted a halted CPU");
  cpu.halted = false;
  cpu.prepare_user_execution_probe();
  cpu.write8(0xa100, 0x90); // Retire a NOP in the actual ring-3 context.
  require(cpu.step() == StepResult::Executed && cpu.cpl() == 3 && cpu.eip == 0xa101,
          "user instruction did not retire in CPL3");
  const auto first_userspace_step = cpu.instructions;
  require(readiness.publish(cpu.user_execution(),0,0) && readiness.ready() &&
          readiness.build_number() == 19045 && readiness.first_userspace_step() == first_userspace_step,
          "did not latch the observed Windows 10 userspace with build and step");
  require(pc.json(readiness.ready()).find("\"windows_ready\":true") != std::string::npos,
          "machine diagnostics omitted the observed Windows readiness");
  require(cpu.cr2 == 0x12345678 && cpu.read64(pdpt_entry) == (upper_directory | 7) &&
          cpu.read64(directory_entry) == (upper_table | 7) && cpu.read64(leaf_entry) == (shared_physical | 5),
          "Windows diagnostic changed CR2 or the mapping's accessed/dirty bits");

  cpu.write64(leaf_entry, 0);
  readiness.publish(cpu.user_execution(),0,0);
  require(readiness.ready() && readiness.first_userspace_step() == first_userspace_step,
          "readiness regressed after observing a different address space");
  readiness.reset();
  require(!readiness.ready() && !readiness.build_number() && !readiness.first_userspace_step(),
          "a new boot retained the previous readiness event");
}
namespace transient_scope {
struct WindowResult {
  bool observed;
  bool marker;
  unsigned cpl;
  bool halted;
};

WindowResult sample_windows(unsigned slice, bool syscall_only) {
  PcMachine pc(4U<<20);
  reverse_windows::PcMotherboardC06 board(pc);
  auto& cpu=pc.cpu;
  WindowsBootReadiness readiness;
  boot_x64(pc);
  cpu.write64(0x1000,0x2007);
  cpu.write64(0x2000,0x3007);
  cpu.write64(0x3000,0x87);
  cpu.write64(pdpt_entry,upper_directory|7);
  cpu.write64(directory_entry,upper_table|7);
  cpu.write64(leaf_entry,shared_physical|5);
  write_windows_identity(cpu,u"X:\\Windows",19041);
  // Program IA32_STAR and IA32_LSTAR with guest WRMSR before starting the sample.
  cpu.efer|=1;
  const auto wrmsr=[&](unsigned n,std::uint64_t value){
    cpu.write8(0xa800,0x0f); cpu.write8(0xa801,0x30); cpu.eip=0xa800;
    cpu.regs[Cpu::ECX]=n; cpu.regs[Cpu::EDX]=value>>32; cpu.regs[Cpu::EAX]=std::uint32_t(value);
    require(cpu.step()==StepResult::Executed,"WRMSR failed");
  };
  wrmsr(0xc0000081U,8ULL<<32);
  wrmsr(0xc0000082U,0xb000);
  cpu.gdtr={0x2f,0x14000};
  cpu.write64(0x14018,0x00af9b000000ffffULL);
  cpu.write64(0x14020,0x00affb000000ffffULL);
  cpu.write64(0x14028,0x00cff3000000ffffULL);
  constexpr std::uint8_t switch_user[]={0x6a,0x2b,0x68,0,0,0x1a,0,0x6a,2,0x6a,0x23,
                                       0x68,0,0xa1,0,0,0x48,0xcf};
  // mov byte ptr [0x11000],0x5a ; syscall
  constexpr std::uint8_t user[]={0xc6,0x04,0x25,0x00,0x10,0x01,0,0x5a,0x0f,0x05};
  cpu.write8(0xb000,0xf4);
  cpu.memory.write_block(0xa000,switch_user,sizeof(switch_user));
  cpu.memory.write_block(0xa100,user,sizeof(user));
  cpu.write8(0x11000,0);
  if (syscall_only) {
    cpu.write8(0xa100,0x0f); cpu.write8(0xa101,0x05);
  }
  board.enable_windows_userspace_probe();
  cpu.eip=0xa000;
  for (unsigned i=0;i<64&&!cpu.halted&&!cpu.fault;++i){
    board.run(slice);
    // Exact calls made by AndroidBootSession::step once ExitBootServices was observed.
    board.publish_windows_userspace(readiness);
  }
  require(!cpu.fault,"Guest faulted");
  if (readiness.ready())
    require(readiness.processor_id()==0 && readiness.user_cr3()==0x1000 &&
            readiness.first_userspace_step()>0,"Wrong CPU or user page tables");
  return {readiness.ready(),cpu.read8(0x11000)==0x5a,cpu.cpl(),cpu.halted};
}

void transient_userspace_test() {
  for (unsigned slice : {1U,128U}) {
    auto work = sample_windows(slice,false);
    require(work.marker && work.observed && work.halted && work.cpl==0, "CPL3 work missed between observations");
    auto call = sample_windows(slice,true);
    require(!call.marker && call.observed && call.halted && call.cpl==0, "First user SYSCALL did not count");
  }
}
} // namespace transient_scope
} // namespace

int main() {
  try {
    readiness_requires_observed_windows_userspace();
    transient_scope::transient_userspace_test();
    std::cout << "WINDOWS_BOOT_READINESS_PASS\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
