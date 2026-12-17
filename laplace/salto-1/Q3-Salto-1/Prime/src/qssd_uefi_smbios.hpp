#pragma once

#include "processor_identity.hpp"
#include "qssd_uefi_memory.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <numeric>
#include <string_view>
#include <vector>

namespace reverse_windows {

// DMTF DSP0134 3.0: the UEFI configuration entry and the structure-table
// addresses are physical, including after SetVirtualAddressMap.
class QssdUefiSmbios {
    using Bytes = std::vector<std::uint8_t>;
    Bytes table_;

    static void put(Bytes& data,unsigned offset,std::uint64_t value,unsigned length) {
        for (unsigned i=0;i<length;++i) data.at(offset+i)=std::uint8_t(value>>(i*8));
    }
    void record(unsigned type,unsigned handle,Bytes fields,std::initializer_list<std::string_view> strings={}) {
        fields[0]=type; fields[1]=fields.size(); put(fields,2,handle,2);
        table_.insert(table_.end(),fields.begin(),fields.end());
        for (auto text:strings) {
            table_.insert(table_.end(),text.begin(),text.end());
            table_.push_back(0);
        }
        if (!strings.size()) table_.push_back(0);
        table_.push_back(0);
    }
    void add_memory(const cosmic_pc::PcMachine& pc,const QssdUefiMemory& memory) {
        constexpr unsigned array_handle=0x1000;
        const auto installed=pc.usable_ram_bytes();
        const auto mib=installed>>20, remainder_kib=(installed>>10)&1023;
        Bytes array(0x17);
        array[4]=3; array[5]=3; array[6]=2; // System board, system memory, ECC unknown.
        put(array,7,installed>>10,4);
        put(array,11,0xfffe,2);
        put(array,13,unsigned(mib!=0)+unsigned(remainder_kib!=0),2);
        record(16,array_handle,array);
        const auto device=[&](unsigned handle,unsigned size,unsigned extended,const char* locator) {
            Bytes dev(0x28);
            put(dev,4,array_handle,2); put(dev,6,0xfffe,2);
            put(dev,8,0xffff,2); put(dev,10,0xffff,2); // No electrical bus width reported.
            put(dev,12,size,2); dev[14]=2; dev[16]=1; dev[18]=2;
            put(dev,19,4,2); put(dev,28,extended,4);
            record(17,handle,dev,{locator});
        };
        if (mib) device(0x1100,mib>=0x7fff?0x7fff:mib,mib>=0x7fff?mib:0,"QRAM");
        if (remainder_kib) device(0x1101,0x8000|remainder_kib,0,"QRAM remainder");
        // Merge adjacent UEFI types backed by the same DRAM. Exclude legacy
        // VGA/ROM and decoded MMIO holes from the physical address ranges.
        std::vector<std::pair<std::uint64_t,std::uint64_t>> spans;
        auto add=[&](std::uint64_t a,std::uint64_t b) {
            if (b<=a) return;
            if (!spans.empty() && spans.back().second==a) spans.back().second=b;
            else spans.emplace_back(a,b);
        };
        for (const auto& range:memory.ranges()) {
            if (range.type==QssdUefiMemory::Mmio) continue;
            const auto end=std::min<std::uint64_t>(range.end,pc.cpu.memory.size());
            add(range.first,std::min(end,cosmic_pc::PcMachine::kConventionalRamEnd));
            add(std::max(range.first,cosmic_pc::PcMachine::kExtendedRamStart),end);
        }
        unsigned handle=0x1300;
        for (const auto& span:spans) {
            Bytes map(0x1f);
            put(map,4,span.first>>10,4); put(map,8,(span.second-1)>>10,4);
            put(map,12,array_handle,2); map[14]=1;
            // The PC supports up to 128 GiB; both KiB offsets fit in 32 bits.
            record(19,handle++,map);
        }
    }
public:
    inline static constexpr std::array<std::uint8_t,16> guid{0x44,0x15,0xfd,0xf2,0x94,0x97,0x2c,0x4a,
                                                            0x99,0x2e,0xe5,0xbb,0xcf,0x20,0xe3,0x94};
    // Reserved by QssdUefiMemory, between the last child load record
    // (0x89000, exclusive) and runtime_code (0x8c000).
    static constexpr std::uint64_t entry=QssdUefiMemory::smbios_data, structures=entry+0x20;
    void install(cosmic_pc::PcMachine& pc,const QssdUefiMemory& memory,
                 const std::array<std::uint8_t,16>& uuid) {
        Bytes bios(0x18);
        bios[4]=1; bios[5]=2; bios[8]=3;
        put(bios,10,1U<<3,8); // No legacy BIOS characteristics reported.
        bios[19]=1U<<3; // UEFI supported.
        std::fill(bios.begin()+20,bios.end(),0xff);
        record(0,0x0000,bios,{"REVERSE","Prime UEFI",ProcessorIdentity::firmware_date(pc.cpu)});
        Bytes system(0x1b);
        system[4]=1; system[5]=2; system[6]=3;
        std::copy(uuid.begin(),uuid.end(),system.begin()+8);
        system[24]=1; system[26]=4; // Other: virtual machine start, no physical wake switch.
        record(1,0x0100,system,{"REVERSE","Prime","C06","REVERSE Windows"});
        Bytes board(0x0f);
        board[4]=1; board[5]=2; board[9]=1; put(board,11,0x0300,2); board[13]=10;
        record(2,0x0200,board,{"REVERSE","C06"});
        Bytes chassis(0x16);
        chassis[4]=1; chassis[5]=1; chassis[9]=chassis[10]=chassis[11]=chassis[12]=2;
        record(3,0x0300,chassis,{"REVERSE"});
        Bytes cpu(0x2a);
        cpu[4]=1; cpu[5]=3; cpu[6]=2; cpu[7]=2; cpu[16]=3;
        cpu[24]=0x41; cpu[25]=2; // Enabled; CPU upgrade unknown.
        for (unsigned off:{26,28,30}) put(cpu,off,0xffff,2);
        const auto topology=pc.cpu.topology();
        cpu[35]=cpu[36]=topology.cores; cpu[37]=topology.logical_processors();
        put(cpu,38, 4|(topology.cores>1?8:0)|(topology.threads_per_core>1?16:0),2);
        record(4,0x0400,cpu,{"CPU0",pc.cpu.cpuid_vendor(),"Mundo X Virtual x86-64"});
        add_memory(pc,memory);
        record(32,0x2000,Bytes(11));
        record(127,0x7f00,Bytes(4));
        if (structures+table_.size()>entry+QssdUefiMemory::page)
            throw std::logic_error("SMBIOS inventory exceeds its reserved range");
        Bytes ep(0x18);
        std::copy_n("_SM3_",5,ep.begin());
        ep[6]=ep.size(); ep[7]=3; ep[10]=1;
        put(ep,12,table_.size(),4); put(ep,16,structures,8);
        ep[5]=std::uint8_t(0U-std::accumulate(ep.begin(),ep.end(),0U));
        pc.cpu.memory.write_block(structures,table_.data(),table_.size());
        pc.cpu.memory.write_block(entry,ep.data(),ep.size());
    }
};

}
