#include "android_boot_session.hpp"
#include "kd_serial.hpp"
#include "kd_snapshot.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace reverse_windows;
using cosmic_pc::Cpu;
unsigned checks=0;
void check(bool v,const char* label){++checks;if(!v)throw std::runtime_error(label);}
void uart(){
  KdSerial s;
  check(s.read(0x3fd,1)==0x60,"empty LSR");
  check(s.write(0x3fb,1,0x80)&&s.write(0x3f8,1,1)&&s.write(0x3f9,1,0),"divisor writes");
  check(s.read(0x3f8,1)==1&&s.read(0x3f9,1)==0,"DLAB divisor read");
  check(s.write(0x3fb,1,3)&&s.write(0x3ff,1,0xa5)&&s.read(0x3ff,1)==0xa5,"scratch and 8N1");
  check(s.write(0x3fc,1,0x1f)&&s.read(0x3fe,1)==0xf0,"modem loopback");
  check(s.write(0x3f8,1,0xa9)&&s.read(0x3fd,1)==0x61&&s.read(0x3f8,1)==0xa9,"loopback data");
  check(s.write(0x3fc,1,3)&&s.write(0x3fa,1,7)&&s.read(0x3fa,1)==0xc1,"polled FIFO IIR");
  std::vector<std::uint8_t> data(KdSerial::capacity+37),received(data.size());
  for(std::size_t i=0;i<data.size();++i)data[i]=std::uint8_t((i*13)^(i>>8));
  check(s.offer(data.data(),1)==0&&s.drain(received.data(),1)==0,"no transport while disconnected");
  s.connected(true);
  check(s.read(0x3fe,1)==0xb0,"connected modem status");
  check(s.offer(data.data(),data.size())==KdSerial::capacity,"RX bounded flow control");
  for(unsigned i=0;i<37;++i)received[i]=s.read(0x3f8,1);
  check(s.offer(data.data()+KdSerial::capacity,37)==37,"RX wrap");
  for(unsigned i=37;i<data.size();++i)received[i]=s.read(0x3f8,1);
  check(received==data&&!(s.read(0x3fd,1)&1),"all RX bytes exact in order");
  for(unsigned i=0;i<KdSerial::capacity;++i)s.write(0x3f8,1,data[i]);
  check(!(s.read(0x3fd,1)&0x20),"TX backpressure");
  check(s.drain(received.data(),37)==37,"TX partial drain");
  for(unsigned i=KdSerial::capacity;i<data.size();++i)s.write(0x3f8,1,data[i]);
  check(s.drain(received.data()+37,received.size()-37)==KdSerial::capacity&&received==data,"TX exact including wrap");
  check(s.offer(data.data(),17)==17&&s.write(0x3fa,1,3)&&!(s.read(0x3fd,1)&1),"RX FIFO clear");
  s.write(0x3f8,1,0xa5);s.connected(false);s.connected(true);
  check(s.drain(received.data(),1)==0,"reconnect no stale bytes");
  s.reset();check(s.read(0x3fb,1)==0&&s.read(0x3fd,1)==0x60,"reset state");
}
void guest(const char* report){
  cosmic_pc::PcMachine pc{64ULL<<20};
  pc.boot_long_mode_demo();pc.run(10000);
  auto& cpu=pc.cpu;
  check(cpu.is_long_mode()&&!cpu.fault,"boot long64");
  PcMotherboardC06 board(pc);
  const auto original=cpu.in_hook(0x3fd,1);
  check(board.kd_serial()==nullptr&&cpu.in_hook(0x3fd,1)==original,"disabled route unchanged");
  const auto has_dbg2=[&] {
    const auto root=AcpiC06::xsdt_address, length=cpu.read32(root+4);
    for(unsigned off=36;off+8<=length;off+=8)
      if(cpu.read64(root+off)==AcpiC06::dbg2_address) return true;
    return false;
  };
  check(!has_dbg2(),"normal XSDT absent COM1");
  board.enable_kd_serial();
  const auto dbg=AcpiC06::dbg2_address;
  const auto info=dbg+cpu.read32(dbg+36);
  const auto gas=info+cpu.read16(info+18);
  unsigned checksum=0;
  for(unsigned i=0;i<cpu.read32(dbg+4);++i) checksum+=cpu.read8(dbg+i);
  check(has_dbg2()&&cpu.read32(dbg)==0x32474244 && !(checksum&255),"opt-in DBG2 and checksum");
  check(cpu.read16(info+12)==0x8000 && cpu.read16(info+14)==0 &&
        cpu.read8(gas)==1 && cpu.read64(gas+4)==0x3f8 && cpu.read16(0x400)==0x3f8,
        "DBG2 and BIOS advertise real polled COM1");
  board.kd_serial()->connected(true);
  const std::uint8_t incoming=0xa7;
  check(board.kd_serial()->offer(&incoming,1)==1,"host RX input");
  // Real x86-64 scalar IN/OUT, not direct calls to UART.
  // MOV DX,03F8; IN AL,DX; MOV BL,AL; MOV AL,69; OUT DX,AL; HLT.
  const std::uint8_t program[]={0x66,0xba,0xf8,0x03,0xec,0x88,0xc3,0xb0,0x69,0xee,0xf4};
  cpu.memory.write_block(0xa000,program,sizeof(program));
  cpu.eip=0xa000;cpu.halted=false;cpu.fault.reset();cpu.regs[Cpu::ESP]=0x10000;cpu.gs_base=0x20000;
  pc.run(30);
  check(!cpu.fault&&cpu.halted&&(cpu.regs[Cpu::EBX]&255)==incoming,"guest actually read port");
  std::uint8_t outgoing=0;
  check(board.kd_serial()->drain(&outgoing,1)==1&&outgoing==0x69,"guest actually wrote port");
  auto steps=cpu.instructions;auto cr3=cpu.cr3;auto rip=cpu.eip;
  std::ostringstream out;kd_snapshot::cpu(out,cpu,0);
  check(cpu.instructions==steps&&cpu.cr3==cr3&&cpu.eip==rip,"read-only CPU capture");
  check(out.str().find("\"bytes_hex\":\"")!=std::string::npos,"actual RAM page captured");
  std::ofstream(report)<<out.str()<<'\n';
  std::ostringstream missing;
  DiagnosticGuestMemory m(cpu);kd_snapshot::page(missing,m,0x0000800000000000ULL);
  check(missing.str().find("noncanonical_address")!=std::string::npos&&missing.str().find("bytes_hex")==std::string::npos,"failed reads are not fabricated");
}
void session(){
  AndroidBootSession m({},0,AndroidBootSession::BootSource::SelfTest,-1,0);
  auto s=m.session_steps();
  check(m.diagnostic(false).find("\"kd_serial\"")==std::string::npos,"normal diagnostic unchanged");
  auto cap=m.kernel_snapshot();
  check(cap.find("\"kd\":null")!=std::string::npos&&cap.find("\"id\":0")!=std::string::npos,"offline capture without KD enabled");
  check(m.session_steps()==s,"snapshot no retired instructions");
  m.enable_kd_serial();m.kd_serial().connected(true);
  check(m.diagnostic(false).find("\"kd_serial\":{")!=std::string::npos,"opt-in report");
  AndroidBootSession late({},0,AndroidBootSession::BootSource::SelfTest,-1,0);
  late.step(0);
  bool rejected=false;
  try {late.enable_kd_serial();} catch(const std::invalid_argument&) {rejected=true;}
  check(rejected,"even zero budget closes the pre-turn KD configuration window");
  AndroidBootSession efi({},0,AndroidBootSession::BootSource::UefiCheck,-1,0);
  check(efi.session_steps()>0,"UEFI enters long mode in the constructor");
  efi.enable_kd_serial();
  check(efi.diagnostic(false).find("\"kd_serial\":{")!=std::string::npos,"UEFI COM1 after setup, before first step");
  efi.step(1);
  rejected=false;
  try {efi.enable_kd_serial();} catch(const std::invalid_argument&) {rejected=true;}
  check(rejected,"UEFI rejects reconfiguration after a guest step");
  check(m.kernel_snapshot().find("\"connected\":true")!=std::string::npos,"snapshot connected status");
}
int main(int argc,char** argv){try{uart();guest(argc>1?argv[1]:"kd-snapshot-test.json");session();std::cout<<"KD_DEBUG_PASS checks="<<checks<<'\n';return 0;}catch(const std::exception& e){std::cerr<<"KD_DEBUG_FAIL "<<e.what()<<'\n';return 1;}}
