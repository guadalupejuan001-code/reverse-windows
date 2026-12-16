#pragma once
#include "c06_motherboard.hpp"

namespace reverse_windows {
// Only called on the disposable POST CPU and installer probes, never on a live guest.
struct PcPowerPost {
  bool tables=false, topology=false, reset=false, routes=false, button=false, directed=false;
  void run(cosmic_pc::PcMachine& pc,PcMotherboardC06& board,unsigned count) {
    using A=AcpiC06;
    pc.enable_guest_restart();
    board.enable_ps2_keyboard();
    board.set_pc_details(true);
    auto& c=pc.cpu;
    c.a20_enabled=true;
    auto sum=[&](unsigned a,unsigned n) {
      unsigned s=0;
      for (unsigned i=0;i<n;++i) s+=c.read8(a+i);
      return (s&255)==0;
    };
    auto table=[&](unsigned a,unsigned signature) {
      if (a<A::reclaim_start || a>A::reclaim_end-36) return false;
      const auto len=c.read32(a+4);
      return (!signature || c.read32(a)==signature) && len>=36 && len<=A::reclaim_end-a && sum(a,len);
    };
    const auto rs=A::rsdp_address, r=A::rsdt_address,x=A::xsdt_address;
    const auto f=A::fadt_address,m=A::madt_address;
    const auto d=c.read32(f+40);
    tables=c.read64(rs)==0x2052545020445352ULL && sum(rs,20) && sum(rs,36) &&
        c.read32(rs+16)==r && c.read64(rs+24)==x &&
        table(r,0x54445352) && table(x,0x54445358) && table(f,0x50434146) &&
        table(d,0x54445344) && c.read64(f+140)==d && c.read32(f+36)==A::facs_address &&
        c.read64(f+132)==A::facs_address && c.read32(A::facs_address)==0x53434146 &&
        c.read32(x+4)>=52 && (c.read32(x+4)-36)%8==0 &&
        c.read32(r+4)==36+(c.read32(x+4)-36)/2 && c.read64(x+36)==f && c.read64(x+44)==m;
    for (unsigned i=0;tables && i<(c.read32(x+4)-36)/8;++i) {
      const auto a=c.read32(r+36+i*4);
      tables=c.read64(x+36+i*8)==a && table(a,0);
    }
    reset=(c.read32(f+112)&(1<<10)) && c.read32(f+116)==0x01000801 &&
          c.read64(f+120)==0x92 && c.read8(f+128)==3;
    constexpr auto io=PcMotherboardC06::kIoApic,lapic=PcMotherboardC06::kLocalApic;
    auto select=[&](unsigned reg){c.write32(io,reg);};
    auto data=[&](){return c.read32(io+0x10);};
    auto set=[&](unsigned v){c.write32(io+0x10,v);};
    topology=table(m,0x43495041) && c.read32(m+4)==66+count*8 &&
        c.read32(m+36)==lapic && c.read16(f+46)==9;
    auto p=m+44;
    for(unsigned i=0;i<count;++i,p+=8) {
      topology=topology && c.read16(p)==0x800 && c.read8(p+2)==i &&
          c.read8(p+3)==i && (c.read32(p+4)&1);
    }
    select(0);
    topology=topology && c.read16(p)==0xc01 && c.read8(p+2)==count &&
        c.read8(p+2)==(data()>>24) && c.read32(p+4)==io && c.read32(p+8)==0 &&
        c.read16(p+12)==0xa02 && c.read8(p+14)==0 && c.read8(p+15)==9 &&
        c.read32(p+16)==9 && c.read16(p+20)==15;
    select(1);
    routes=data()==0x00170020;
    for(unsigned line=0;line<24;++line){
      const unsigned n=0x10+line*2;
      select(n+1); set((line%count)<<24);
      routes=routes && data()==((line%count)<<24);
      set(0);
      select(n);set(0x10040+line);
      routes=routes && data()==0x10040+line;
      set(0x10000);
    }
    c.write32(lapic+0xf0,0x11ff);
    select(0x22);set(0xa051);
    board.press_power_button();
    button=!(c.read32(f+112)&16U) && (c.in_hook(0x600,2).value_or(0)&256) &&
        !(data()&0x4000) && c.out_hook(0x602,2,256) && (data()&0x4000) &&
        (c.read32(lapic+0x220)&(1U<<17)) && c.out_hook(0x600,2,1) &&
        (c.in_hook(0x600,2).value_or(0)&256) && c.out_hook(0x600,2,256) &&
        c.in_hook(0x600,2)==0;
    c.write32(io+0x40,0x52);
    directed=(data()&0x4000) && (c.read32(lapic+0x30)&(1<<24)) &&
        (c.read32(lapic+0xf0)&0x1000);
    c.write32(io+0x40,0x51);
    directed=directed && !(data()&0x4000);
  }
  void append(std::ostream& out) const {
    out<<",\"acpi_tables\":"<<tables<<",\"madt_topology\":"<<topology
       <<",\"acpi_reset\":"<<reset<<",\"ioapic_24\":"<<routes
       <<",\"acpi_power_sci\":"<<button<<",\"ioapic_eoi\":"<<directed;
  }
};
}
