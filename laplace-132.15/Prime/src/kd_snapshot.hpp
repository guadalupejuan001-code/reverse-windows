#pragma once
#include "diagnostic_guest_memory.hpp"
#include "kd_nt_symbols.hpp"
#include <array>
#include <ostream>
#include <iomanip>

namespace reverse_windows {
// JSON view of the registers and selected pages of each started virtual CPU.
namespace kd_snapshot {
inline void hex64(std::ostream& out,std::uint64_t v){
  const auto flags=out.flags(); const auto fill=out.fill();
  out<<'"'<<"0x"<<std::hex<<std::setw(16)<<std::setfill('0')<<v<<'"';
  out.flags(flags);out.fill(fill);
}
inline void bytes(std::ostream& out,const std::uint8_t* p,std::size_t n){
  constexpr char digits[]="0123456789abcdef";
  out<<'"';for(std::size_t i=0;i<n;++i)out<<digits[p[i]>>4]<<digits[p[i]&15];out<<'"';
}
// Page-bounded so an inaccessible next page cannot hide a successful read.
inline void page(std::ostream& out,const DiagnosticGuestMemory& memory,std::uint64_t va){
  const auto base=va&~std::uint64_t{4095};
  std::array<std::uint8_t,4096> data{};
  auto r=memory.read(base,data.data(),data.size());
  out<<"{\"va\":";hex64(out,base);
  out<<",\"status\":\""<<guest_read_error_name(r.error)<<"\",\"physical_status\":\""
     <<cosmic_pc::diagnostic_read_status_name(r.physical_status)<<'"';
  if(r.success){out<<",\"gpa\":";hex64(out,r.spans.front().gpa);out<<",\"bytes_hex\":";bytes(out,data.data(),data.size());}
  else {out<<",\"fault_va\":";hex64(out,r.fault_va);}
  out<<'}';
}
inline void cpu(std::ostream& out,const cosmic_pc::Cpu& cpu,unsigned id,std::uint64_t kernel_base=0){
  static constexpr const char* names[]={"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
  out<<"{\"id\":"<<id<<",\"mode\":\""<<cpu.mode_name()<<"\",\"cpl\":"<<cpu.cpl()<<",\"steps\":"<<cpu.instructions
     <<",\"halted\":"<<(cpu.halted?"true":"false")<<",\"rip\":";hex64(out,cpu.eip);
  out<<",\"nt_symbol\":";kd_nt_symbols::write(out,cpu,kernel_base);
  out<<",\"rflags\":";hex64(out,cpu.eflags);out<<",\"cr0\":";hex64(out,cpu.cr0);
  out<<",\"cr2\":";hex64(out,cpu.cr2);out<<",\"cr3\":";hex64(out,cpu.cr3);
  out<<",\"cr4\":";hex64(out,cpu.cr4);out<<",\"efer\":";hex64(out,cpu.efer);
  out<<",\"gs_base\":";hex64(out,cpu.gs_base);out<<",\"fs_base\":";hex64(out,cpu.fs_base);
  out<<",\"lstar\":";hex64(out,cpu.diagnostic_lstar());out<<",\"gpr\":{";
  for(unsigned i=0;i<16;++i){if(i)out<<',';out<<'"'<<names[i]<<"\":";hex64(out,cpu.regs[i]);}
  out<<"},\"pages\":{";
  if(cpu.is_long_mode()){
    DiagnosticGuestMemory m(cpu);
    out<<"\"rip\":";page(out,m,cpu.eip);
    const auto rsp=cpu.regs[cosmic_pc::Cpu::ESP];
    out<<",\"rsp\":";page(out,m,rsp);
    const auto stack_page=rsp&~std::uint64_t{4095};
    if(stack_page<=UINT64_MAX-4096){out<<",\"rsp_next\":";page(out,m,stack_page+4096);}
    out<<",\"gs\":";page(out,m,cpu.gs_base);
  }
  out<<"}}";
}
} // namespace kd_snapshot
} // namespace reverse_windows
