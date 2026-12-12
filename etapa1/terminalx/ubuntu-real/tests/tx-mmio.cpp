// Compare the CPU bus before and after C06 certifies the upper MMIO limit.
// Count dispatches directly. The checks below do not assume a host clock speed.
#include "android_boot_session.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using Session=reverse_windows::AndroidBootSession;
constexpr std::uint64_t GiB=1ULL<<30, high=16*GiB, floor_addr=0xe0000000ULL;
static void need(bool ok,const char* s){if(!ok)throw std::runtime_error(s);}
int main() try {
    PcMachine pc(PcMachine::high_ram_address_space(64*GiB,true),64ULL<<20);
    auto& c=pc.cpu;
    c.memory.configure_seeded_field(0,1<<20,true);
    std::array<std::uint8_t,64> a{},b{};
    {
        PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,Session::kPrimeCpuTopology,true);
        unsigned count=0;
        board.inspect_configured_processors([&](const cosmic_pc::Cpu& x){
            need(x.mmio_range_claim_floor==floor_addr && x.mmio_range_claim_ceiling==4*GiB,"CPU map");
            count++;
        });
        need(count==16,"16 processors");
        c.a20_enabled=true;
        const auto range=c.mmio_range_claim_hook;
        const auto byte=c.mmio_claim_hook;
        unsigned ranges=0,bytes=0;
        c.mmio_range_claim_hook=[&](auto p,auto n){++ranges;return range(p,n);};
        c.mmio_claim_hook=[&](auto p){++bytes;return byte(p);};
        auto pass=[&](std::uint64_t base){
            bytes=ranges=0;
            for (unsigned n=0;n<4096;++n) {
                auto addr=base+n*a.size();
                a.fill(static_cast<unsigned char>(n));
                need(c.try_write_ram_block(addr,a.data(),a.size()),"bus store");
                need(c.try_read_ram_block(addr,b.data(),b.size()) && a==b,"bus load");
                c.write8(addr,n^0x37); need(c.read8(addr)==std::uint8_t(n^0x37),"scalar");
            }
            return bytes+ranges;
        };
        c.mmio_range_claim_ceiling=0;
        auto before=pass(high);
        need(bytes==8192 && ranges==8192+4096*c.memory.compact_writes_enabled(),"reference count");
        c.mmio_range_claim_ceiling=4*GiB;
        auto after=pass(high);
        need(!after && !pass(1ULL<<24) && !pass(4*GiB),"outside MMIO");
        need(!c.try_read_ram_block(0xfee00000,b.data(),4) &&
             !c.try_write_ram_block(0xfec00000,a.data(),4),"APICs");
        auto prior=ranges;
        (void)c.try_read_ram_block(floor_addr-32,b.data(),64);
        need(ranges==prior+1,"straddling lower boundary");
        (void)c.try_read_ram_block(4*GiB-32,b.data(),64);
        need(ranges==prior+2,"straddling upper boundary");
        need(!c.try_read_ram_block(UINT64_MAX-7,b.data(),16),"wrap");
        need(!c.try_read_ram_block(c.memory.size()-16,b.data(),32),"size");
        c.a20_enabled=false;
        need(!c.try_read_ram_block(high+(1<<20)-16,b.data(),32),"A20 discontinuity");
        c.mmio_range_claim_hook=range; c.mmio_claim_hook=byte;
        std::cout<<"TX_MMIO_HIGH cpus="<<count<<" lookups_before="<<before<<" lookups_after="<<after<<'\n';
    }
    need(!c.mmio_range_claim_ceiling&&!c.mmio_range_claim_floor,"detach");
    unsigned touches=0;
    c.mmio_claim_hook=[](auto p){return p==high;};
    c.mmio_range_claim_hook=[&](auto p,auto n){++touches;return p<=high && n>high-p;};
    {
        PcMotherboardC06 board(pc);
        c.a20_enabled=true;
        need(!c.mmio_range_claim_ceiling && !c.mmio_range_claim_floor,"custom device");
        need(!c.try_read_ram_block(high-16,b.data(),32)&&!c.try_write_ram_block(high,a.data(),16),
             "external MMIO in high RAM");
        need(c.try_read_ram_block(high+1,b.data(),16) && touches==3,"custom map");
    }
    need(c.mmio_claim_hook(high)&&c.mmio_range_claim_hook(high,1),"restore external");
    std::cout<<"TX_MMIO_PASS bounds=1 overlapping=1 APIC=1 A20=1 external_device=1\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
