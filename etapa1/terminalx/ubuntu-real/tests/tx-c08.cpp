// Run with EGL_PLATFORM=surfaceless on Linux. CPU -> C06 -> PCI -> C08 -> DMA.
// The reference path writes all nine parameters, the ticket and the doorbell.
#include "android_boot_session.hpp"
#include <array>
#include <iostream>
#include <filesystem>
#include <unistd.h>

using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using Mode=cosmic_pc::Cpu::LaplaceCycleMode;
using Color=std::array<std::uint32_t,96*96>;
static void need(bool ok,const char *name) { if(!ok) throw std::runtime_error(name); }

static void run(const std::filesystem::path& vram) {
    PcMachine pc(PcMachine::high_ram_address_space(64ULL<<30,true),64ULL<<20);
    auto& c=pc.cpu;
    c.memory.configure_seeded_field(0,1<<20,true);
    PcMotherboardC06 board(pc,nullptr,{},0,vram);
    auto *gpu=board.attached_gpu();
    need(gpu && gpu->config_write(4,2,6),"PCI");
    c.a20_enabled=true;
    auto read=[&](unsigned r){return c.read32(RWGPU_BAR_DEFAULT+r);};
    auto send=[&](unsigned r,unsigned v){c.write32(RWGPU_BAR_DEFAULT+r,v);};
    need(read(RWGPU_REG_MAGIC)==RWGPU_MAGIC,"BAR");
    need(!(read(RWGPU_REG_CAPS)&RWGPU_CAP_LAPLACE_FRAME),"feature when disabled");
    board.set_laplace_cycle_mode(Mode::Act);
    need(read(RWGPU_REG_CAPS)&RWGPU_CAP_LAPLACE_FRAME,"GLES and Laplace");
    constexpr std::uint64_t vb=(16ULL<<30)+0x1000,fb=(48ULL<<30)+0x2000;
    constexpr unsigned red=0xff0000ff,green=0xff00ff00,blue=0xffff0000,black=0xff000000;
    RwGpuVertex v[]={{-.45,-.45,.2,1,green},{.45,-.45,.2,1,green},{0,.45,.2,1,green},
        {-.95,-.95,.6,1,red},{.95,-.95,.6,1,red},{0,.95,.6,1,red}};
    auto set=[&](){
        send(RWGPU_REG_OFFSET_LO,std::uint32_t(vb));send(RWGPU_REG_OFFSET_HI,vb>>32);
        send(RWGPU_REG_AUX_LO,std::uint32_t(fb));send(RWGPU_REG_AUX_HI,fb>>32);
        send(RWGPU_REG_LENGTH,sizeof(v));send(RWGPU_REG_LENGTH_HI,0);
        send(RWGPU_REG_WIDTH,96);send(RWGPU_REG_HEIGHT,96);send(RWGPU_REG_CLEAR_RGBA,black);
    };
    auto frame=[&](unsigned ticket,bool fast){
        c.memory.write_block(vb,reinterpret_cast<std::uint8_t*>(v),sizeof(v));
        // A cache hit must restore pixels even when the destination was changed.
        c.memory.fill(fb,0xa5,sizeof(Color));
        if(!fast) {
            set();send(RWGPU_REG_TICKET,ticket);send(RWGPU_REG_DOORBELL,RWGPU_DRAW_READBACK);
        } else send(RWGPU_REG_LAPLACE_FRAME,ticket);
        need(read(RWGPU_REG_COMPLETED)==ticket && read(RWGPU_REG_STATUS)==RWGPU_OK,"frame ticket");
        need(read(RWGPU_REG_RESULT_LO)==sizeof(Color),"bytes");
        Color buf;
        c.memory.read_block(fb,reinterpret_cast<std::uint8_t*>(buf.data()),sizeof(buf));
        return buf;
    };
    const auto start=gpu->mmio_writes();
    const auto first=frame(1,false);
    const auto legacy=gpu->mmio_writes()-start;
    std::cout<<"TX_C08_COLOR "<<std::hex<<first[0]<<" "<<first[48*96+48]<<" "<<first[80*96+48]<<std::dec<<"\n";
    need(first[0]==black && first[48*96+48]==green && first[80*96+48]==blue,"depth/BGRA");
    const auto same=frame(2,true);
    const auto fused=gpu->mmio_writes()-start-legacy;
    need(first==same && legacy==11 && fused==1,"full frame or port count");
    for(unsigned i=0;i<3;++i)v[i].rgba=blue;
    const auto changed=frame(3,true);
    need(changed[48*96+48]==red && changed==frame(4,false),"changed geometry");
    send(RWGPU_REG_LAPLACE_FRAME,4);
    need(read(RWGPU_REG_STATUS)==RWGPU_INVALID && read(RWGPU_REG_COMPLETED)==4,"duplicate ticket");
    c.write8(RWGPU_BAR_DEFAULT+RWGPU_REG_LAPLACE_FRAME,5);
    need(read(RWGPU_REG_COMPLETED)==4,"partial write");
    send(RWGPU_REG_AUX_HI,0);
    send(RWGPU_REG_AUX_LO,RWGPU_BAR_DEFAULT);
    send(RWGPU_REG_LAPLACE_FRAME,5);
    need(read(RWGPU_REG_STATUS)==RWGPU_INVALID && read(RWGPU_REG_COMPLETED)==5,"DMA into MMIO");
    set();
    gpu->config_write(4,2,2);
    send(RWGPU_REG_LAPLACE_FRAME,6);
    need(read(RWGPU_REG_STATUS)==RWGPU_UNAVAILABLE,"bus master required");
    gpu->config_write(4,2,6);
    board.set_laplace_cycle_mode(Mode::Off);
    send(RWGPU_REG_LAPLACE_FRAME,7);
    need(read(RWGPU_REG_COMPLETED)==6 && !(read(RWGPU_REG_CAPS)&RWGPU_CAP_LAPLACE_FRAME),"off");
    need(changed==frame(7,false),"legacy recovery");
    std::cout<<"TX_C08_BUS_PASS old_writes="<<legacy<<" steady_writes="<<fused
             <<" identical_bytes="<<sizeof(Color)<<" dma_source_GiB=16 dma_target_GiB=48\n";
    gpu->write_json(std::cout);std::cout<<'\n';
}
int main() try {
    char name[]="/tmp/tx-c08-XXXXXX";
    need(mkdtemp(name)!=nullptr,"temp");
    auto dir=std::filesystem::path(name);
    try { run(dir/"c08.rqvd"); } catch (...) {std::filesystem::remove_all(dir);throw;}
    std::filesystem::remove_all(dir);
    return 0;
} catch(const std::exception& e){std::cerr<<"TX_C08_FAIL "<<e.what()<<'\n';return 1;}
