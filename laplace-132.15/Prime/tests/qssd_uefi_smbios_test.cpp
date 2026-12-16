#include "qssd_uefi_entry.hpp"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>

namespace {
using namespace reverse_windows;
using Guid=QssdUefiVariables::Guid;
constexpr std::uint64_t expected_ram=64ULL<<30;

void check(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

Guid boot(const std::filesystem::path& file) {
    cosmic_pc::PcMachine pc(cosmic_pc::PcMachine::high_ram_address_space(expected_ram,true));
    auto& cpu=pc.cpu;
    cpu.configure_topology({8,2},0);
    QssdUefiEntry firmware(pc,file);
    firmware.self_test();
    const auto st=QssdUefiServices::system_table;
    const auto config=cpu.read64(st+112);
    check(cpu.read64(st+104)==2,"unexpected EFI configuration table count");
    check(cpu.read64(config+16)==AcpiC06::rsdp_address,"ACPI entry changed");
    Guid guid{};
    cpu.memory.read_block(config+24,guid.data(),guid.size());
    check(guid==QssdUefiSmbios::guid,"missing SMBIOS3 GUID");
    const auto ep=cpu.read64(config+40);
    check(ep%16==0 && cpu.read32(ep)==0x334d535f && cpu.read8(ep+4)=='_' &&
          cpu.read8(ep+6)==24 && cpu.read8(ep+7)==3,"invalid SMBIOS3 entry point");
    QssdUefiMemory memory;
    memory.reset(pc,0x100000,0x101000,0x102000);
    const auto mapped_page=std::find_if(memory.ranges().begin(),memory.ranges().end(),[ep](const auto& range) {
        return range.first<=ep && range.end>=ep+QssdUefiMemory::page && range.type==QssdUefiMemory::AcpiNvs;
    });
    check(mapped_page!=memory.ranges().end(),"SMBIOS must survive ExitBootServices in ACPI NVS");
    unsigned sum=0;for (unsigned i=0;i<24;++i) sum+=cpu.read8(ep+i);
    check((sum&255U)==0,"invalid SMBIOS entry checksum");
    const auto start=cpu.read64(ep+16);
    const auto size=cpu.read32(ep+12);
    check(size>0 && size<4096,"structure table extent invalid");
    const auto end=start+size;
    Guid uuid{};
    std::set<unsigned> types,handles;
    std::uint64_t mapped=0,ram=0;
    for (auto pos=start;pos<end;) {
        const auto type=cpu.read8(pos),len=cpu.read8(pos+1);
        check(len>=4 && pos+len+2<=end,"bad formatted record boundary");
        check(handles.insert(cpu.read16(pos+2)).second,"duplicate SMBIOS handle");
        types.insert(type);
        if (type==1) cpu.memory.read_block(pos+8,uuid.data(),uuid.size());
        if (type==4) check(cpu.read8(pos+35)==8 && cpu.read8(pos+36)==8 &&
                           cpu.read8(pos+37)==16,"wrong CPU topology");
        if (type==16) check(cpu.read32(pos+7)*1024ULL==expected_ram &&
                            cpu.read16(pos+13)==1,"wrong installed capacity");
        if (type==17) {
            check(cpu.read16(pos+4)==0x1000 && cpu.read16(pos+12)==0x7fff,"bad memory device");
            ram+=std::uint64_t(cpu.read32(pos+28))<<20;
        }
        if (type==19) {
            check(cpu.read16(pos+12)==0x1000,"missing array reference");
            const auto a=cpu.read32(pos+4)==UINT32_MAX?cpu.read64(pos+15):std::uint64_t(cpu.read32(pos+4))*1024;
            const auto b=cpu.read32(pos+8)==UINT32_MAX?cpu.read64(pos+23)+1:(std::uint64_t(cpu.read32(pos+8))+1)*1024;
            check(a<b && !(a<0x100000 && b>0xa0000) &&
                  !(a<0x48000000 && b>0x40000000) && !(a<0x100000000 && b>0xfec00000),
                  "memory inventory overlaps a physical hole");
            mapped+=b-a;
        }
        pos+=len;
        while (pos+1<end && cpu.read16(pos)!=0) ++pos;
        check(pos+1<end,"unterminated SMBIOS record");
        pos+=2;
        if(type==127) check(pos==end,"trailing record after end of table");
    }
    check(types==std::set<unsigned>({0,1,2,3,4,16,17,19,32,127}),"missing inventory");
    check(ram==expected_ram && mapped==pc.usable_ram_bytes() && ram==mapped,"RAM span mismatch");
    return uuid;
}
}
int main(){try{
    auto prefix=(std::filesystem::temp_directory_path()/"prime-smbios-XXXXXX").string();
    check(::mkdtemp(prefix.data()),"cannot create test directory");
    const std::filesystem::path dir=prefix;
    struct Cleanup {std::filesystem::path dir; ~Cleanup(){std::error_code ec;std::filesystem::remove_all(dir,ec);}} cleanup{dir};
    const auto first=dir/"first.rqvd",second=dir/"second.rqvd",moved=dir/"moved.rqvd";
    using Store=QssdUefiVariables;
    const Store::Key key{Store::global_guid,u"BootOrder"};
    constexpr auto attrs=Store::boot|Store::runtime|Store::nonvolatile;
    // Build the variable-only journal used by existing Prime releases, before
    // adding the system-identity sector. Guest variables occupy at most 64 KiB.
    {
        Store old(first);
        old.begin_boot();
        check(old.set(key,attrs,{1,0},false)==Store::success,"old NV fixture creation");
    }
    const auto uuid=boot(first);
    check((uuid[7]>>4)==4 && (uuid[8]&0xc0)==0x80,"invalid stored UUID");
    {
        Store bank(first);bank.begin_boot();
        Store::Value v{};
        check(bank.read(key,false,v)==Store::success && v.data==std::vector<std::uint8_t>({1,0}),"old variable lost");
        check(bank.set(key,attrs,{2,0},false)==Store::success && bank.system_uuid()==uuid,"variable write changed UUID");
    }
    {
        Store bank(first);bank.begin_boot();Store::Value v{};
        check(bank.read(key,false,v)==Store::success && v.data==std::vector<std::uint8_t>({2,0}) &&
              bank.system_uuid()==uuid,"reopened variable or UUID incorrect");
    }
    const auto original_size=std::filesystem::file_size(first);
    check(boot(first)==uuid && std::filesystem::file_size(first)==original_size,"UUID regenerated on reboot");
    std::filesystem::rename(first,moved);
    check(boot(moved)==uuid && std::filesystem::file_size(moved)==original_size,"UUID changed after relocation");
    check(boot(second)!=uuid,"two machines got the same UUID");
    check(boot({})==boot({}),"diskless reference UUID changed");
    std::cout<<"UEFI_SMBIOS_PASS checksum=1 cores=8 threads=16 usable_bytes="<<expected_ram
             <<" ranges_match=1 reboot=1 relocation=1 independent=1 no_rewrite=1 v79_nvram_migration=1\n";
    return 0;
} catch(const std::exception& e){std::cerr<<"UEFI_SMBIOS_FAIL "<<e.what()<<'\n';return 1;}}
