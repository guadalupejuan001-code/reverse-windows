#include "c06_motherboard.hpp"
#include "windows_boot_readiness.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using reverse_windows::PcMotherboardC06;
using reverse_windows::WindowsBootReadiness;

constexpr std::uint64_t shared_physical=0x1d000, upper_directory=0x1b000, upper_table=0x1c000;
constexpr std::uint64_t pdpt_entry=0x2008, directory_entry=upper_directory+511*8;
constexpr std::uint64_t leaf_entry=upper_table+480*8;

void require(bool condition,const char* reason) {
  if(!condition) throw std::runtime_error(reason);
}

void boot_x64(PcMachine& pc) {
  pc.boot_long_mode_demo();
  for(unsigned i=0;i<5000 && !pc.cpu.is_long_mode();++i)
    require(pc.cpu.step()!=StepResult::Faulted,"long-mode bootstrap failed");
  require(pc.cpu.is_long_mode() && pc.cpu.cpl()==0,"BSP did not boot to CPL0");
}

void configure_user_ap(Cpu& cpu, bool identity_in_user_root, bool identity_in_kernel_root) {
  // Identity mapping for the trampoline, code, stack and marker. Only the
  // second PDPT slot differs between the user and (KPTI-like) kernel roots.
  cpu.write64(0x1000,0x2007); cpu.write64(0x2000,0x3007); cpu.write64(0x3000,0x87);
  cpu.write64(0x18000,0x17007); cpu.write64(0x17000,0x3007);
  cpu.write64(pdpt_entry,identity_in_user_root ? upper_directory|7 : 0);
  cpu.write64(0x17008,identity_in_kernel_root ? upper_directory|7 : 0);
  cpu.write64(directory_entry,upper_table|7);
  cpu.write64(leaf_entry,shared_physical|5);
  constexpr char16_t root[]=u"X:\\Windows";
  for(std::size_t i=0;i<sizeof(root)/sizeof(*root);++i)
    cpu.write16(shared_physical+0x30+2*i,root[i]);
  cpu.write32(shared_physical+0x260,19041);
  cpu.write32(shared_physical+0x26c,10);
  cpu.write32(shared_physical+0x270,0);

  // The AP uses its own GDTR and programs STAR/LSTAR with guest WRMSR.
  cpu.write16(0x2800,0x2f); cpu.write32(0x2802,0x14000);
  cpu.write64(0x14008,0x00af9b000000ffffULL);
  cpu.write64(0x14010,0x00cf93000000ffffULL);
  cpu.write64(0x14018,0x00af9b000000ffffULL);
  cpu.write64(0x14020,0x00affb000000ffffULL);
  cpu.write64(0x14028,0x00cff3000000ffffULL);
  static constexpr std::uint8_t startup[]{
    0xfa,0x31,0xc0,0x8e,0xd8,0x0f,0x01,0x16,0,0x28,  // CLI, DS=0, LGDT [2800h]
    0x0f,0x20,0xe0,0x66,0x83,0xc8,0x20,0x0f,0x22,0xe0,  // CR4.PAE
    0x66,0xb8,0,0x10,0,0,0x0f,0x22,0xd8,  // CR3=1000h
    0x66,0xb9,0x80,0,0,0xc0,0x0f,0x32,0x66,0x0d,1,1,0,0,0x0f,0x30,  // EFER.LME|SCE
    0x66,0xb9,0x81,0,0,0xc0,0x66,0x31,0xc0,0x66,0xba,8,0,0,0,0x0f,0x30,  // STAR
    0x66,0xb9,0x82,0,0,0xc0,0x66,0xb8,0,0xb0,0,0,0x66,0x31,0xd2,0x0f,0x30,  // LSTAR
    0x0f,0x20,0xc0,0x66,0x0d,1,0,0,0x80,0x0f,0x22,0xc0,  // CR0.PG|PE
    0x66,0xea,0,0xa0,0,0,0x18,0  // far jump into 64-bit code
  };
  static constexpr std::uint8_t enter[]{
    0xbc,0,0x90,1,0,                         // MOV ESP,19000h
    0x6a,0x2b,0x68,0,0,0x1a,0,0x6a,2,0x6a,0x23,0x68,0,0xa1,0,0,0x48,0xcf  // IRETQ
  };
  // The marker is only set by a CPL3 instruction. SYSCALL then switches back
  // to the kernel, where MOV CR3 switches to the kernel-only page table.
  static constexpr std::uint8_t user[]{0xc6,4,0x25,0,0x10,1,0,0x5a,0x0f,0x05};
  static constexpr std::uint8_t kernel[]{0xb8,0,0x80,1,0,0x0f,0x22,0xd8,0xf4};
  cpu.memory.write_block(0x9000,startup,sizeof(startup));
  cpu.memory.write_block(0xa000,enter,sizeof(enter));
  cpu.memory.write_block(0xa100,user,sizeof(user));
  cpu.memory.write_block(0xb000,kernel,sizeof(kernel));
  cpu.write8(0x11000,0);
  cpu.write8(0x8000,0xf4);
  cpu.eip=0x8000;
  cpu.cr3=0x18000;  // BSP runs exclusively in the synthetic kernel address space.
}

enum class PeerWrite {None, Supervisor, InvalidIdentity, Independent, ValidNewIdentity};

void prepare_peer_write(Cpu& bsp,PeerWrite action) {
  std::uint32_t va=0x12000,value=0x01020304;  // Unrelated RAM by default.
  if(action==PeerWrite::Supervisor) {
    va=leaf_entry; value=shared_physical|1;
  } else if(action==PeerWrite::InvalidIdentity) {
    va=shared_physical+0x260; value=19046;
  } else if(action==PeerWrite::ValidNewIdentity) {
    constexpr std::uint32_t alternate=0x1e000;
    std::array<std::uint8_t,4096> page{};
    bsp.memory.read_block(shared_physical,page.data(),page.size());
    bsp.memory.write_block(alternate,page.data(),page.size());
    bsp.write32(alternate+0x260,19044);
    va=leaf_entry; value=alternate|5;
  }
  // Ring-0 BSP commits a real MOV DWORD PTR [VA],imm32 and returns to HLT.
  bsp.write8(0xc000,0xc7); bsp.write8(0xc001,4); bsp.write8(0xc002,0x25);
  bsp.write32(0xc003,va); bsp.write32(0xc007,value); bsp.write8(0xc00b,0xf4);
}

struct RunResult {
  bool reached_iret=false, marker=false, ap_halted=false;
  unsigned ap_cpl=0;
  std::uint64_t ap_cr3=0, ap_steps=0;
};

RunResult run_ap(PcMachine& pc, PcMotherboardC06& board, WindowsBootReadiness& ready,
                 unsigned grant, bool publish=true, PeerWrite peer_write=PeerWrite::None) {
  if(peer_write!=PeerWrite::None) prepare_peer_write(pc.cpu,peer_write);
  pc.cpu.write32(PcMotherboardC06::kLocalApic+0x300,0x000c0609); // SIPI to AP1 at 9000h.
  RunResult result;
  for(unsigned turn=0;turn<1024 && !result.ap_halted;++turn) {
    board.run(grant);
    if(publish) board.publish_windows_userspace(ready);
    bool at_entry=false;
    board.inspect_started_processors_with_id([&](const Cpu& cpu,unsigned id) {
      require(!cpu.fault,"guest CPU faulted");
      if(id==0) {
        require(cpu.cpl()==0 && cpu.cr3==0x18000,"BSP entered unexpected context");
        return false;
      }
      result.ap_halted=cpu.halted;
      result.ap_cpl=cpu.cpl();
      result.ap_cr3=cpu.cr3;
      result.ap_steps=cpu.instructions;
      if(cpu.cpl()==3 && cpu.eip==0xa100) {
        at_entry=true;
        result.reached_iret=true;
        require(!ready.ready(),"IRETQ alone was accepted before any CPL3 instruction retired");
      }
      return false;
    });
    if(at_entry && peer_write!=PeerWrite::None) {
      auto& bsp=pc.cpu;
      require(bsp.halted && bsp.cr3==0x18000,"BSP was not parked in the kernel");
      bsp.halted=false; bsp.eip=0xc000;
      require(bsp.step()==StepResult::Executed && bsp.eip==0xc00b && !bsp.fault,
              "peer write did not retire in the BSP");
      require(bsp.read32(bsp.read32(0xc003))==bsp.read32(0xc007),
              "peer store did not change the expected RAM location");
      bsp.step();
      require(bsp.halted && !bsp.fault,"BSP did not park after its write");
      peer_write=PeerWrite::None;
    }
  }
  result.marker=pc.cpu.read8(0x11000)==0x5a;
  require(result.marker && result.ap_halted && result.ap_cpl==0 && result.ap_cr3==0x18000,
          "AP did not finish the CPL3 store, SYSCALL and kernel CR3 switch");
  return result;
}

struct Fixture {
  PcMachine pc{4U<<20};
  PcMotherboardC06 board{pc,nullptr,{},0,{},nullptr,{2,1}};
  WindowsBootReadiness ready;

  Fixture() { boot_x64(pc); }
};

std::uint64_t positive(unsigned grant) {
  Fixture f;
  configure_user_ap(f.pc.cpu,true,false);
  f.board.enable_windows_userspace_probe();
  const auto out=run_ap(f.pc,f.board,f.ready,grant);
  require(grant!=1 || out.reached_iret,"single-step control did not expose IRETQ boundary");
  require(f.ready.ready() && f.ready.processor_id()==1 && f.ready.user_cr3()==0x1000 &&
          f.ready.build_number()==19041 && f.ready.first_userspace_step() &&
          f.ready.first_userspace_step()<=out.ap_steps,
          "CPL3 retire on AP1 was lost or attributed to the wrong CPU or address space");
  return f.ready.first_userspace_step();
}

void negative_cases() {
  for(unsigned which=0;which<3;++which) {
    Fixture f;
    configure_user_ap(f.pc.cpu,which!=0,true);
    if(which==1) f.pc.cpu.write64(leaf_entry,shared_physical|1); // Supervisor-only.
    if(which==2) f.pc.cpu.write32(shared_physical+0x260,19046); // Unsupported build.
    f.board.enable_windows_userspace_probe();
    run_ap(f.pc,f.board,f.ready,128);
    require(!f.ready.ready(),"kernel-only identity, mapping or unsupported build claimed userspace");
  }
}

void mapping_at_retirement(std::uint64_t expected_step) {
  const std::array<PeerWrite,4> writes{PeerWrite::Supervisor,PeerWrite::InvalidIdentity,
                                        PeerWrite::Independent,PeerWrite::ValidNewIdentity};
  std::array<unsigned,4> observed{};
  std::array<std::uint64_t,4> steps{};
  for(std::size_t i=0;i<writes.size();++i) {
    Fixture f;
    configure_user_ap(f.pc.cpu,true,false);
    f.board.enable_windows_userspace_probe();
    const auto run=run_ap(f.pc,f.board,f.ready,1,true,writes[i]);
    require(run.reached_iret,"guest did not reach inter-CPU write boundary");
    observed[i]=f.ready.build_number();
    steps[i]=f.ready.first_userspace_step();
  }
  std::cout<<"AP_READINESS_PEER_WRITE supervisor_build="<<observed[0]
           <<" invalid_identity_build="<<observed[1]<<" independent_build="<<observed[2]
           <<" valid_remap_build="<<observed[3]<<" independent_step="<<steps[2]
           <<" remap_step="<<steps[3]<<"\n";
  require(observed==std::array<unsigned,4>{0,0,19041,19044} &&
          steps[2]==expected_step && steps[3]==expected_step,
          "stale KUSER mapping/identity or unrelated peer write changed first user retirement");
}

void ap_init_before_publication(std::uint64_t expected_step) {
  Fixture f;
  configure_user_ap(f.pc.cpu,true,false);
  f.board.enable_windows_userspace_probe();
  run_ap(f.pc,f.board,f.ready,128,false);
  require(!f.ready.ready(),"fixture published the latch before delivering INIT");
  f.pc.cpu.write32(PcMotherboardC06::kLocalApic+0x300,0x000c4500); // INIT to AP1.
  for(unsigned turn=0;turn<16 && f.board.processors_started()!=1;++turn)
    f.board.run(128);
  require(f.board.processors_started()==1,"AP did not return to wait-for-SIPI");
  f.board.publish_windows_userspace(f.ready);
  require(f.ready.ready() && f.ready.processor_id()==1 && f.ready.user_cr3()==0x1000 &&
          f.ready.first_userspace_step()==expected_step,
          "INIT discarded previous CPL3 work or attributed it to a new CPU epoch");
}

void handoff_with_ap_at_user_entry(std::uint64_t expected_step) {
  Fixture f;
  configure_user_ap(f.pc.cpu,true,false);
  f.pc.cpu.write32(PcMotherboardC06::kLocalApic+0x300,0x000c0609);
  bool at_entry=false;
  std::uint64_t before=0;
  for(unsigned turn=0;turn<1024 && !at_entry;++turn) {
    f.board.run(1);
    f.board.inspect_started_processors_with_id([&](const Cpu& cpu,unsigned id) {
      if(id==1 && cpu.cpl()==3 && cpu.eip==0xa100) {
        require(!cpu.fault && cpu.cr3==0x1000,"unexpected state at first user RIP");
        at_entry=true;
        before=cpu.instructions;
      }
      return false;
    });
  }
  // IRETQ ran in CPL0. AP1 points at the first MOV byte [11000h],5Ah;
  // no userspace opcode in this guest has retired when the handoff occurs.
  require(at_entry && before+1==expected_step && !f.pc.cpu.read8(0x11000),
          "handoff did not occur before AP's first user instruction");
  f.board.enable_windows_userspace_probe();
  f.board.run(128);
  f.board.publish_windows_userspace(f.ready);
  require(f.pc.cpu.read8(0x11000)==0x5a,"first post-handoff MOV did not retire");
  bool kernel_return=false;
  f.board.inspect_started_processors_with_id([&](const Cpu& cpu,unsigned id) {
    if(id==1) kernel_return=cpu.halted && !cpu.fault && cpu.cpl()==0 && cpu.cr3==0x18000;
    return false;
  });
  std::cout<<"AP_HANDOFF_IN_USER before_user_retirements=0 ap_steps_at_iret="<<before
           <<" first_opcode=mov_byte_0x5a returned_to_kernel="<<kernel_return
           <<" ready="<<f.ready.ready()<<" detection_step="<<f.ready.first_userspace_step()<<"\n";
  require(kernel_return && f.ready.ready() && f.ready.processor_id()==1 &&
          f.ready.user_cr3()==0x1000 && f.ready.first_userspace_step()==expected_step,
          "post-handoff execution of an AP already in CPL3 went unobserved");
}

void handoff_and_reset() {
  Fixture f;
  configure_user_ap(f.pc.cpu,true,false);
  const auto previous=run_ap(f.pc,f.board,f.ready,128);
  require(!f.ready.ready(),"CPL3 execution before handoff produced a userspace latch");
  f.board.enable_windows_userspace_probe();
  f.board.run(128);
  f.board.publish_windows_userspace(f.ready);
  bool no_new_retirement=false;
  f.board.inspect_started_processors_with_id([&](const Cpu& cpu,unsigned id) {
    if(id==1) no_new_retirement=cpu.halted && cpu.cpl()==0 && cpu.instructions==previous.ap_steps;
    return false;
  });
  require(no_new_retirement && !f.ready.ready(),"arming the probe replayed pre-handoff work");
  std::cout<<"AP_HANDOFF_AFTER_USER after_handoff_retirements=0 ready=0\n";

  boot_x64(f.pc);
  configure_user_ap(f.pc.cpu,true,false);
  f.board.enable_windows_userspace_probe();
  run_ap(f.pc,f.board,f.ready,128);
  require(f.ready.ready(),"second boot did not observe valid CPL3");
  f.pc.reset();
  f.ready.reset();
  f.board.publish_windows_userspace(f.ready);
  require(!f.ready.ready(),"machine reset retained AP evidence");
  boot_x64(f.pc);
  configure_user_ap(f.pc.cpu,false,true);
  f.board.enable_windows_userspace_probe();
  run_ap(f.pc,f.board,f.ready,128);
  require(!f.ready.ready(),"invalid third boot inherited an older CPL3 latch");
}
}  // namespace

int main() {
  try {
    const auto single=positive(1),bulk=positive(128);
    require(single==bulk,"observation step changed with host slice length");
    mapping_at_retirement(single);
    ap_init_before_publication(single);
    negative_cases();
    handoff_and_reset();
    handoff_with_ap_at_user_entry(single);
    std::cout<<"WINDOWS_AP_READINESS_PASS cpu=1 cpl3_cr3=0x1000 final_cr3=0x18000"
             <<" grant_1_first_step="<<single<<" grant_128_first_step="<<bulk
             <<" init_preserved=1 kernel_only=0 supervisor=0 wrong_build=0 pre_handoff=0 reset_stale=0\n";
    return 0;
  } catch(const std::exception& error) {
    std::cerr<<error.what()<<'\n'; return 1;
  }
}
