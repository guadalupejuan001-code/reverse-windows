// Deterministic motherboard tests with no disk or OS. Export the actual AML
// consumed by ACPICA so the byte checks and the external parser are independent.
#include "pc_power_post.hpp"
#include <fstream>
#include <iostream>
using namespace reverse_windows;
using A=AcpiC06;
using B=PcMotherboardC06;
static unsigned checks=0;
static void require(bool value,const char *why){
    ++checks;
    if(!value)throw std::runtime_error(why);
}
int main(int argc,char** argv) try{
    for (unsigned n:{1U,2U,4U,8U,16U}) {
        cosmic_pc::PcMachine pc(16ULL<<20);
        pc.boot_long_mode_demo();
        pc.enable_guest_restart();
        B board(pc,nullptr,{},0,{},nullptr,{n==16?8U:n,n==16?2U:1U});
        board.set_pc_details(true);
        board.enable_ps2_keyboard();
        auto& cpu=pc.cpu;
        cpu.a20_enabled=true;
        const auto io=B::kIoApic,lap=B::kLocalApic;
        auto read=[&](){return cpu.read32(io+16);};
        auto set=[&](unsigned v){cpu.write32(io+16,v);};
        auto reg=[&](unsigned i){cpu.write32(io,i);};
        constexpr unsigned level=0xa051,masked=1U<<16,remote=1U<<14;
        cpu.write32(lap+0xf0,0x1ff);
        reg(0x22);set(level|masked);
        board.press_power_button();
        require(cpu.in_hook(0x600,2)==256,"power status while disabled");
        require(cpu.out_hook(0x602,2,257),"enable timer and power");
        require(!(read()&remote),"masked input became pending");
        set(level);
        require((read()&remote)!=0,"unmask did not sample held input");
        set(masked|0x2051);
        require(!(read()&remote),"stuck remote IRR after edge conversion");
        set(level);
        require((read()&remote)!=0,"level restore");
        cpu.write32(io+0x40,0x51);
        require((read()&remote)!=0,"held input did not retrigger");
        require(cpu.out_hook(0x600,2,256),"button acknowledgement");
        cpu.write32(io+0x40,0x55);
        require((read()&remote)!=0,"unrelated EOI cleared input");
        cpu.write32(io+0x40,0x51);
        require(!(read()&remote),"acknowledged input did not release");
        pc.device_batch_advance_hook(A::pm_timer_half_period+1);
        board.press_power_button();
        require(cpu.in_hook(0x600,2)==257,"concurrent PM events");
        require(cpu.out_hook(0x600,2,1) && cpu.in_hook(0x600,2)==256,"timer cleared button");
        require(cpu.out_hook(0x600,2,256) && cpu.in_hook(0x600,2)==0,"power W1C");
        cpu.write32(io+0x40,0x51);
        require(!(read()&remote),"timer plus power remote IRR");
        // A held level must be reevaluated when its logical CPU target appears.
        reg(0x23);set(1U<<24);reg(0x22);set(level|0x800);
        board.press_power_button();
        require(!(read()&remote),"logical route without target");
        cpu.write32(lap+0xd0,1U<<24);
        require(read()&remote,"missed logical target");
        pc.reset();
        cpu.a20_enabled=true;reg(0x22);
        require(read()==masked && cpu.in_hook(0x600,4)==0,"reset leaked a request");
        require((cpu.read32(lap+0xf0)&0x1100)==0,"reset leaked SVR bits");
        PcPowerPost post;
        post.run(pc,board,n);
        require(post.tables && post.topology && post.reset && post.routes && post.button && post.directed,"live POST");
        if(n==16 && argc>1){
            const unsigned d=cpu.read32(A::fadt_address+40),len=cpu.read32(d+4);
            std::vector<std::uint8_t> blob(len);
            cpu.memory.read_block(d,blob.data(),blob.size());
            std::ofstream file(argv[1],std::ios::binary);
            file.write(reinterpret_cast<const char*>(blob.data()),blob.size());file.close();
            require(bool(file),"AML export");
        }
        std::cout<<"POWER_TOPOLOGY_PASS cpus="<<n<<" routes=24 masked=1 level_to_edge=1"
                 <<" held=1 wrong_eoi=1 w1c=1 logical=1 reset=1\n";
    }
    std::cout<<"PRIME_POWER_PASS checks="<<checks<<"\n";
    return 0;
}catch(const std::exception& e){std::cerr<<"PRIME_POWER_FAIL "<<e.what()<<'\n';return 1;}
