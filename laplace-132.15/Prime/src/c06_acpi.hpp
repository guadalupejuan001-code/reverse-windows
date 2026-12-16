#pragma once
// ACPI discovery and fixed resources for the C06 virtual motherboard.
#include "hpet_c06.hpp"
#include "pc_machine.hpp"
#include "prime_pci_ecam.hpp"
#include "tpm_crb.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace reverse_windows {
class AcpiC06 {
 public:
  static constexpr std::uint32_t rsdp_address=0xE0000;
  static constexpr std::uint32_t rsdt_address=0xE0100;
  static constexpr std::uint32_t xsdt_address=0xE0180;
  static constexpr std::uint32_t fadt_address=0xE0200;
  static constexpr std::uint32_t madt_address=0xE0400;
  static constexpr std::uint32_t dsdt_address=0xE0600;
  static constexpr std::uint32_t smp_dsdt_address=0xE1000;
  static constexpr std::uint32_t tpm2_address=0xE0900;
  static constexpr std::uint32_t phat_address=0xE0A00;
  static constexpr std::uint32_t mcfg_address=0xE0C00;
  static constexpr std::uint32_t hpet_address=0xE0D00;
  static constexpr std::uint32_t dbg2_address=0xE0E00;
  // Firmware tables can be reclaimed after discovery. The writable FACS
  // occupies a separate NVS page for the duration of the guest session.
  static constexpr std::uint32_t reclaim_start=rsdp_address;
  static constexpr std::uint32_t reclaim_end=0xE2000;
  static constexpr std::uint32_t facs_address=reclaim_end;
  static constexpr std::uint32_t nvs_end=facs_address+0x1000;
  static_assert((rsdp_address & 15U) == 0 && (facs_address & 63U) == 0);
  enum class ResetReason : std::uint8_t { ColdBoot=1, ColdReset=2 };
  struct TpmLog { std::uint64_t address; std::uint32_t bytes; };
  static constexpr std::uint32_t pci_config_ports=0xCF8;
  static constexpr std::uint32_t primary_ide_ports=0x1F0;
  static constexpr std::uint32_t primary_ide_control=0x3F6;
  static constexpr std::uint32_t secondary_ide_ports=0x170;
  static constexpr std::uint32_t secondary_ide_control=0x376;
  static constexpr std::uint32_t pm_event_port=0x600;
  static constexpr std::uint32_t pm_control_port=0x604;
  static constexpr std::uint32_t pm_timer_port=0x608;
  static constexpr unsigned sci_irq=9;
  static constexpr std::uint16_t timer_event=1U, power_event=1U<<8;
  // PcMachine decodes the system-control port. Bit 0 requests the platform
  // reset while bit 1 keeps A20 enabled up to the reset boundary.
  static constexpr std::uint16_t reset_port=0x92;
  static constexpr std::uint8_t reset_value=3;
  static constexpr std::uint32_t reset_supported=1U<<10;
  static constexpr std::uint32_t pm_timer_mask=0x00ffffff;
  static constexpr std::uint32_t pm_timer_half_period=0x00800000;
  static constexpr std::size_t madt_bytes=74;
  static constexpr unsigned ioapic_id(unsigned logical_processors) noexcept {
    return logical_processors;
  }

  static void u16(std::vector<std::uint8_t>& b,std::size_t at,std::uint16_t v){
    if(at+2>b.size())throw std::out_of_range("ACPI u16");
    for(unsigned i=0;i<2;++i)b[at+i]=std::uint8_t(v>>(i*8));
  }
  static void u32(std::vector<std::uint8_t>& b,std::size_t at,std::uint32_t v){
    if(at+4>b.size())throw std::out_of_range("ACPI u32");
    for(unsigned i=0;i<4;++i)b[at+i]=std::uint8_t(v>>(i*8));
  }
  static void u64(std::vector<std::uint8_t>& b,std::size_t at,std::uint64_t v){
    if(at+8>b.size())throw std::out_of_range("ACPI u64");
    for(unsigned i=0;i<8;++i)b[at+i]=std::uint8_t(v>>(i*8));
  }
  static void checksum(std::vector<std::uint8_t>& b,std::size_t slot,std::size_t n){
    if(n>b.size()||slot>=n)throw std::out_of_range("ACPI checksum field");
    b[slot]=0;
    unsigned sum=0;for(std::size_t i=0;i<n;++i)sum+=b[i];
    b[slot]=std::uint8_t(0U-sum);
  }
  static std::vector<std::uint8_t> table(const char* signature,std::size_t size,std::uint8_t revision=1){
    if(size<36||size>4096)throw std::invalid_argument("ACPI table bounds");
    std::vector<std::uint8_t> b(size,0);
    std::memcpy(b.data(),signature,4);u32(b,4,std::uint32_t(size));
    b[8]=revision;
    std::memcpy(b.data()+10,"REVERS",6);
    std::memcpy(b.data()+16,"RVPC2026",8);
    u32(b,24,1);
    std::memcpy(b.data()+28,"RWPC",4);u32(b,32,1);
    return b;
  }
  static void publish(cosmic_pc::Cpu& cpu,std::uint32_t address,std::vector<std::uint8_t> b){
    if(address<reclaim_start||address>=reclaim_end||b.size()>reclaim_end-address)
      throw std::runtime_error("ACPI table leaves the firmware table pages");
    checksum(b,9,b.size());
    cpu.memory.write_block(address,b.data(),b.size());
  }
 private:
  static void gas(std::vector<std::uint8_t>& table,std::size_t at,
                  unsigned bits,unsigned access,std::uint32_t port) {
    table[at]=1; // System I/O.
    table[at+1]=std::uint8_t(bits);
    table[at+3]=std::uint8_t(access);
    u64(table,at+4,port);
  }
  static std::vector<std::uint8_t> reset_health_table(ResetReason reason) {
    // ACPI 6.6, Reset Reason Health Record. GUID fields use EFI byte order.
    constexpr std::size_t header_bytes=36, data_offset=0x74, data_bytes=116;
    constexpr std::size_t record_bytes=data_offset+data_bytes;
    constexpr std::size_t record=header_bytes, path=record+28, data=record+data_offset;
    constexpr std::size_t vendor_node_bytes=84;
    constexpr std::array<std::uint8_t,16> signature{
        0xe2,0x4c,0x01,0x7a,0x63,0xf2,0x77,0x4b,0xb8,0x8a,0xe6,0x33,0x6b,0x78,0x2c,0x14};
    auto phat=table("PHAT",header_bytes+record_bytes);
    u16(phat,record,1); // Firmware Health Data Record.
    u16(phat,record+2,record_bytes);
    phat[record+4]=1;
    phat[record+7]=1; // These are expected cold boots and resets.
    std::copy(signature.begin(),signature.end(),phat.begin()+record+8);
    u32(phat,record+24,data_offset);
    phat[path]=0x01;
    phat[path+1]=0x04; // VenHw with the fixed-width vendor payload zeroed.
    u16(phat,path+2,vendor_node_bytes);
    std::copy(signature.begin(),signature.end(),phat.begin()+path+4);
    phat[path+vendor_node_bytes]=0x7f;
    phat[path+vendor_node_bytes+1]=0xff;
    u16(phat,path+vendor_node_bytes+2,4);
    phat[data]=0x01; // Unknown source. No unobserved hardware claims.
    phat[data+3]=static_cast<std::uint8_t>(reason);
    return phat; // Source, sub-source, and optional vendor count remain zero.
  }
  static std::vector<std::uint8_t> dsdt_aml(bool ide, bool pci_mmio, unsigned processors, bool ps2,
                                          bool tpm,bool kd,bool kd_irq,bool pc) {
    // Name(\_S5, Package(){5, 5}).
    std::vector<std::uint8_t> aml{0x08,0x5c,'_','S','5','_',0x12,0x06,0x02,0x0a,0x05,0x0a,0x05};
    // S5 has the two SLP_TYP values followed by two reserved entries.
    if(pc) {
      aml[7]=8; aml[8]=4;
      aml.insert(aml.end(),{0x00,0x00});
    }
    const auto finish_large_package=[&](std::size_t length_offset){
      const auto size=aml.size()-length_offset;
      if(size>0xfffU)throw std::length_error("AML package exceeds two-byte length");
      aml[length_offset]=std::uint8_t(0x40U|(size&0x0fU));
      aml[length_offset+1]=std::uint8_t(size>>4U);
    };
    const auto scope_length=aml.size()+1;
    aml.insert(aml.end(),{0x10,0,0,0x5c,'_','S','B','_'});
    const auto root_length=aml.size()+2;
    aml.insert(aml.end(),{
      0x5b,0x82,0,0,'P','C','I','0',
      // PNP0A08 for ECAM, PNP0A03 for the legacy CF8/CFC-only bridge.
      0x08,'_','H','I','D',0x0c,0x41,0xd0,0x0a,std::uint8_t(pci_mmio ? 0x08 : 0x03)
    });
    if (pci_mmio)
      aml.insert(aml.end(),{0x08,'_','C','I','D',0x0c,0x41,0xd0,0x0a,0x03});
    aml.insert(aml.end(),{
      0x08,'_','U','I','D',0x00, // PciRoot(0) in the EFI storage device paths
      0x08,'_','S','E','G',0x00, // segment 0
      0x08,'_','B','B','N',0x00  // base bus 0
    });
    const auto crs_length=aml.size()+6;
    aml.insert(aml.end(),{0x08,'_','C','R','S',0x11,0,0,0x0a,0});
    const auto resource_start=aml.size();
    const auto word_range=[&](std::uint8_t type,std::uint8_t flags,
                              std::uint16_t first,std::uint16_t count){
      const auto at=aml.size();
      aml.insert(aml.end(),{0x88,0x0d,0x00,type,0x0c,flags});
      aml.resize(at+16);
      u16(aml,at+8,first);
      u16(aml,at+10,std::uint16_t(first+count-1));
      u16(aml,at+14,count);
    };
    word_range(2,0,PrimePciEcam::start_bus,
        pci_mmio ? PrimePciEcam::end_bus-PrimePciEcam::start_bus+1 : 1);
    if(ide){
      word_range(1,3,secondary_ide_ports,8);
      word_range(1,3,primary_ide_ports,8);
      word_range(1,3,secondary_ide_control,1);
      word_range(1,3,primary_ide_control,1);
    }
    if(pci_mmio) {
      // DWordMemory produced by PCI0, fixed min/max, positive decode, read/write.
      const auto at = aml.size();
      aml.insert(aml.end(), {0x87, 0x17, 0x00, 0x00, 0x0c, 0x01});
      aml.resize(at + 26, 0);
      const auto base = cosmic_pc::PcMachine::kPciMmioBase;
      const auto bytes = cosmic_pc::PcMachine::kPciMmioBytes;
      u32(aml, at + 10, static_cast<std::uint32_t>(base));
      u32(aml, at + 14, static_cast<std::uint32_t>(base + bytes - 1));
      u32(aml, at + 22, static_cast<std::uint32_t>(bytes));
    }
    aml.insert(aml.end(),{0x79,0x00}); // EndTag. IDE uses fixed IRQ14/15.
    aml[resource_start-1]=std::uint8_t(aml.size()-resource_start);
    finish_large_package(crs_length);
    // No device routes interrupts through PCI INTx in this profile.
    aml.insert(aml.end(),{0x08,'_','P','R','T',0x12,0x02,0x00});
    if(pci_mmio) finish_large_package(root_length);
    // PNP0C02 consumes the configuration resources; neither CF8/CFC nor
    // ECAM is a producer window available for PCI device BAR allocation.
    // On PCIe it sits directly below \_SB, beside the PCI host bridge.
    const auto reserved_length=aml.size()+2;
    aml.insert(aml.end(),{
      0x5b,0x82,0,'R','E','S','0',
      0x08,'_','H','I','D',0x0c,0x41,0xd0,0x0c,0x02, // EISAID("PNP0C02")
      0x08,'_','C','R','S',0x11,0,0x0a,0
    });
    const auto reserved_resources=aml.size();
    aml.insert(aml.end(),{
      0x47,0x01, // 16-bit I/O decode, same minimum and maximum port.
      std::uint8_t(pci_config_ports),std::uint8_t(pci_config_ports>>8),
      std::uint8_t(pci_config_ports),std::uint8_t(pci_config_ports>>8),1,8
    });
    const auto fixed_memory=[&](std::uint32_t base,std::uint32_t bytes) {
      const auto at=aml.size();
      aml.insert(aml.end(),{0x86,9,0,1}); // Memory32Fixed, read/write.
      aml.resize(at+12);
      u32(aml,at+4,base);u32(aml,at+8,bytes);
    };
    if(pci_mmio) fixed_memory(PrimePciEcam::base,PrimePciEcam::bytes);
    aml.insert(aml.end(),{0x79,0});
    aml[reserved_resources-1]=std::uint8_t(aml.size()-reserved_resources);
    aml[reserved_resources-3]=std::uint8_t(aml.size()-reserved_resources+3);
    aml[reserved_length]=std::uint8_t(aml.size()-reserved_length);
    if(!pci_mmio) finish_large_package(root_length);
    // Namespace resources match the early-boot HPET table. The OSPM
    // chooses comparator IRQs because this block has no legacy routing.
    const auto hpet_length=aml.size()+2;
    aml.insert(aml.end(),{0x5b,0x82,0,0,'H','P','E','T',
        0x08,'_','H','I','D',0x0c,0x41,0xd0,0x01,0x03, // PNP0103
        0x08,'_','U','I','D',0x00,
        0x08,'_','C','R','S',0x11,0x11,0x0a,14});
    fixed_memory(HpetC06::base,HpetC06::aperture);
    aml.insert(aml.end(),{0x79,0});
    finish_large_package(hpet_length);
    if(kd) {
      const auto length=aml.size()+2;
      aml.insert(aml.end(),{0x5b,0x82,0,0,'C','O','M','1',
          0x08,'_','H','I','D',0x0c,0x41,0xd0,0x05,0x01, // PNP0501
          0x08,'_','U','I','D',0x01});
      if(kd_irq)  // Interrupt-driven console: IO(0x3F8,8) and IRQNoFlags(){4}.
        aml.insert(aml.end(),{0x08,'_','C','R','S',0x11,16,0x0a,13,
            0x47,1,0xf8,3,0xf8,3,1,8,0x22,0x10,0x00,0x79,0});
      else
        aml.insert(aml.end(),{0x08,'_','C','R','S',0x11,13,0x0a,10,
            0x47,1,0xf8,3,0xf8,3,1,8,0x79,0}); // polled UART, no IRQ claimed
      finish_large_package(length);
    }
    if (ps2) {
      for (bool mouse : {false,true}) {
        const auto length = aml.size()+2;
        aml.insert(aml.end(),{0x5b,0x82,0,0});
        const char* name=mouse ? "MOU0" : "KBD0";
        aml.insert(aml.end(),name,name+4);
        aml.insert(aml.end(),{0x08,'_','H','I','D',0x0c,0x41,0xd0,
                              std::uint8_t(mouse ? 0x0f : 0x03),std::uint8_t(mouse ? 0x13 : 0x03)});
        const auto size=std::uint8_t(mouse ? 5 : 21);
        aml.insert(aml.end(),{0x08,'_','C','R','S',0x11,std::uint8_t(size+3),0x0a,size});
        if(!mouse)for(std::uint8_t port : {0x60,0x64})
          aml.insert(aml.end(),{0x47,1,port,0,port,0,1,1});
        aml.insert(aml.end(),{0x22,std::uint8_t(mouse?0:2),std::uint8_t(mouse?16:0),0x79,0});
        finish_large_package(length);
      }
    }
    if (tpm) {
      const auto length=aml.size()+2;
      aml.insert(aml.end(),{0x5b,0x82,0,0,'T','P','M','0',
          0x08,'_','H','I','D',0x0d,'M','S','F','T','0','1','0','1',0,
          0x08,'_','C','R','S',0x11,0x11,0x0a,14,
          0x86,9,0,1}); // Memory32Fixed, read/write.
      const auto resource=aml.size();
      aml.resize(resource+8);
      u32(aml,resource,TpmCrb::base);
      u32(aml,resource+4,TpmCrb::aperture);
      aml.insert(aml.end(),{0x79,0});
      finish_large_package(length);
    }
    if (pc) {
      // Fixed PC/AT devices use ISA resources, outside the PCI BAR window.
      auto legacy=[&](const char *name,unsigned suffix, unsigned port,unsigned count,
                      int irq, unsigned second=0) {
        const auto length=aml.size()+2;
        aml.insert(aml.end(),{0x5b,0x82,0,0});
        aml.insert(aml.end(),name,name+4);
        aml.insert(aml.end(),{0x08,'_','H','I','D',0x0c,0x41,0xd0,
            std::uint8_t(suffix>>8),std::uint8_t(suffix),0x08,'_','C','R','S',0x11,0,0x0a,0});
        const auto start=aml.size();
        auto io=[&](unsigned addr,unsigned bytes){
          aml.insert(aml.end(),{0x47,1,std::uint8_t(addr),0,std::uint8_t(addr),0,1,std::uint8_t(bytes)});
        };
        io(port,count);
        if (second) io(second,count);
        if (irq>=0) aml.insert(aml.end(),{0x22,std::uint8_t(1U<<irq),std::uint8_t((1U<<irq)>>8)});
        aml.insert(aml.end(),{0x79,0});
        aml[start-1]=std::uint8_t(aml.size()-start);
        aml[start-3]=std::uint8_t(aml.size()-start+3);
        finish_large_package(length);
      };
      legacy("PIC0",0x0000,0x20,2,2,0xa0);
      legacy("TIMR",0x0100,0x40,4,0);
      legacy("RTC0",0x0b00,0x70,2,8);
    }
    constexpr char digits[] = "0123456789ABCDEF";
    for (unsigned id = 0; (pc || processors > 1) && id < processors; ++id) {
      const auto cpu_length = aml.size() + 2;
      aml.insert(aml.end(), {
        0x5b,0x82,0,0,'C','P','0',std::uint8_t(digits[id]),
        0x08,'_','H','I','D',0x0d,'A','C','P','I','0','0','0','7',0,
        0x08,'_','U','I','D',0x0a,std::uint8_t(id)
      });
      finish_large_package(cpu_length);
    }
    finish_large_package(scope_length);
    return aml;
  }

 public:
  static void install(cosmic_pc::Cpu& cpu,bool ide,bool pci_msi_device=false,bool ps2=false,
                      bool tpm=false,TpmLog tpm_log={},ResetReason reset_reason=ResetReason::ColdBoot,bool kd=false,
                      bool kd_irq=false,bool pc=false) {
    if(cpu.memory.size()<0x100000)throw std::runtime_error("ACPI BIOS RAM unavailable");
    const auto processors = cpu.topology().logical_processors();
    const auto dsdt_pointer = processors > 1 ? smp_dsdt_address : dsdt_address;
    // RSDP 2.0: ACPI 1.0 prefix plus 64-bit XSDT pointer and full checksum.
    std::vector<std::uint8_t> rsdp(36,0);
    std::memcpy(rsdp.data(),"RSD PTR ",8);
    std::memcpy(rsdp.data()+9,"REVERS",6);
    rsdp[15]=2;u32(rsdp,16,rsdt_address);
    u32(rsdp,20,36);u64(rsdp,24,xsdt_address);
    checksum(rsdp,8,20);checksum(rsdp,32,36);
    cpu.memory.write_block(rsdp_address,rsdp.data(),rsdp.size());

    std::array<std::uint32_t,7> roots{fadt_address,madt_address};
    std::size_t count=2;
    if(tpm)roots[count++]=tpm2_address;
    roots[count++]=phat_address;
    if(pci_msi_device)roots[count++]=mcfg_address;
    roots[count++]=hpet_address;
    if(kd) {
      roots[count++]=dbg2_address;
      constexpr char path[]="\\_SB_.COM1";
      constexpr unsigned info=44,gas_offset=22,size_offset=34,path_offset=38;
      auto dbg=table("DBG2",info+path_offset+sizeof(path),0);
      u32(dbg,36,info); u32(dbg,40,1);
      u16(dbg,info+1,path_offset+sizeof(path)); dbg[info+3]=1;
      u16(dbg,info+4,sizeof(path)); u16(dbg,info+6,path_offset);
      u16(dbg,info+12,0x8000); // serial port, subtype 0 = 16550 compatible
      u16(dbg,info+18,gas_offset); u16(dbg,info+20,size_offset);
      gas(dbg,info+gas_offset,8,1,0x3f8); u32(dbg,info+size_offset,8);
      std::memcpy(dbg.data()+info+path_offset,path,sizeof(path));
      publish(cpu,dbg2_address,std::move(dbg));
      const std::array<std::uint8_t,2> com1{0xf8,3};
      cpu.memory.write_block(0x400,com1.data(),com1.size()); // PC BIOS Data Area COM1
    }
    auto rsdt=table("RSDT",36+4*count);
    auto xsdt=table("XSDT",36+8*count);
    for(std::size_t i=0;i<count;++i){
      u32(rsdt,36+4*i,roots[i]);u64(xsdt,36+8*i,roots[i]);
    }
    publish(cpu,rsdt_address,std::move(rsdt));
    publish(cpu,xsdt_address,std::move(xsdt));

    publish(cpu,phat_address,reset_health_table(reset_reason));

    if(pci_msi_device){
      auto mcfg=table("MCFG",60);
      u64(mcfg,44,PrimePciEcam::base);
      u16(mcfg,52,PrimePciEcam::segment);
      mcfg[54]=PrimePciEcam::start_bus;
      mcfg[55]=PrimePciEcam::end_bus;
      publish(cpu,mcfg_address,std::move(mcfg));
    }
    auto hpet=table("HPET",56);
    u32(hpet,36,HpetC06::event_timer_block_id);
    hpet[41]=64; // System-memory GAS, zero bit offset.
    u64(hpet,44,HpetC06::base);
    u16(hpet,53,HpetC06::minimum_periodic_ticks);
    publish(cpu,hpet_address,std::move(hpet));

    if (tpm) {
      auto tpm2=table("TPM2",76,4);
      u64(tpm2,40,TpmCrb::control_area);
      u32(tpm2,48,7); // Command Response Buffer, register start.
      if (tpm_log.address && tpm_log.bytes) {
        u32(tpm2,64,tpm_log.bytes);
        u64(tpm2,68,tpm_log.address);
      }
      publish(cpu,tpm2_address,std::move(tpm2));
    }

    // Legacy FADT registers are backed by the C06 ACPI PM I/O subset.
    auto fadt=table("FACP",244,4);
    u32(fadt,36,facs_address);
    u32(fadt,40,dsdt_pointer); // DSDT 32-bit physical address
    u16(fadt,46,sci_irq);
    u32(fadt,56,pm_event_port);
    u32(fadt,64,pm_control_port);
    u32(fadt,76,pm_timer_port);
    fadt[88]=4;fadt[89]=2;fadt[91]=4;
    fadt[108]=0x32;          // CMOS century register
    // Legacy devices and 8042 are present, legacy VGA probing is disabled.
    // The PCI devices in the MMIO window deliver message interrupts through LAPIC.
    constexpr std::uint16_t legacy_boot_flags=0x07, msi_not_supported=0x08;
    u16(fadt,109,legacy_boot_flags | (pci_msi_device ? 0 : msi_not_supported));
    if (pc) {
      // Prime PC wires a fixed power button, S5 and the existing cold-reset
      // circuit. There is no fixed sleep button, no S1-S4 and no 32-bit timer.
      u32(fadt,112,0x20U | reset_supported);
      gas(fadt,116,8,1,reset_port);
      fadt[128]=reset_value;
    } else u32(fadt,112,0x30);
    u64(fadt,132,facs_address);
    u64(fadt,140,dsdt_pointer); // X_DSDT
    gas(fadt,148,32,2,pm_event_port); // Two 16-bit registers.
    gas(fadt,172,16,2,pm_control_port);
    gas(fadt,208,32,3,pm_timer_port);
    publish(cpu,fadt_address,std::move(fadt));

    // FACS is writable firmware memory and has no SDT header or checksum.
    std::vector<std::uint8_t> facs(64,0);
    std::memcpy(facs.data(),"FACS",4);
    u32(facs,4,std::uint32_t(facs.size()));
    facs[32]=1;
    cpu.memory.write_block(facs_address,facs.data(),facs.size());

    auto madt=table("APIC",madt_bytes + 8 * (processors - 1),3);
    u32(madt,36,cosmic_pc::PcMachine::kLocalApicAddress);u32(madt,40,1); // 8259 PIC present.
    std::size_t entry = 44;
    for (unsigned id = 0; id < processors; ++id, entry += 8) {
      madt[entry + 1] = 8;
      madt[entry + 2] = madt[entry + 3] = std::uint8_t(id);
      u32(madt,entry + 4,1);
    }
    madt[entry]=1;madt[entry+1]=12;madt[entry+2]=std::uint8_t(ioapic_id(processors));
    u32(madt,entry+4,cosmic_pc::PcMachine::kIoApicAddress);
    entry+=12;
    madt[entry]=2;madt[entry+1]=10;madt[entry+3]=sci_irq; // ISA SCI maps to the same GSI.
    u32(madt,entry+4,sci_irq);u16(madt,entry+8,0x0f); // Active-low, level-triggered.
    publish(cpu,madt_address,std::move(madt));

    const auto aml=dsdt_aml(ide,pci_msi_device,processors,ps2,tpm,kd,kd_irq,pc);
    auto dsdt=table("DSDT",36+aml.size(),2);
    if(dsdt_pointer==dsdt_address && dsdt.size()>tpm2_address-dsdt_address)
      throw std::length_error("Single-processor ACPI namespace overlaps the TPM table");
    std::copy(aml.begin(),aml.end(),dsdt.begin()+36);
    publish(cpu,dsdt_pointer,std::move(dsdt));
  }
};
} // namespace reverse_windows
