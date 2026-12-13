#include "c06_motherboard.hpp"
#include <array>
#include <stdexcept>
#include <iostream>

using reverse_windows::PcMotherboardC06;
using cosmic_pc::PcMachine;
using cosmic_pc::Cpu;
using Byte=std::uint8_t;

static void test(bool threaded, bool direct) {
    PcMachine pc(16U<<20);
    pc.boot_demo();
    pc.enable_guest_restart();
    PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{8,2});
    board.set_pc_details(true);
    if(threaded){board.enable_threaded_smp(8);board.enable_adaptive_bus(true);board.set_causal_wait(true);}
    auto& c=pc.cpu;
    c.reset(0,0x7200);
    c.a20_enabled=true;
    c.write16(0x2800,23);
    c.write32(0x2802,0x2810);
    c.write64(0x2818,0x00cf9a000000ffffULL);
    c.write64(0x2820,0x00cf92000000ffffULL);
    c.write16(0x2806,0x7ff);c.write32(0x2808,0x1000);
    c.write64(0x1000+8*0x51,0x00008e0000089200ULL);
    const Byte trampoline[]={
        0xfa,0x0f,0x01,0x16,0,0x28,0x0f,0x20,0xc0,0x0c,1,0x0f,0x22,0xc0,
        0x66,0xea,0x20,0x90,0,0,8,0};
    const Byte start[]={
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xd0, // flat DS/SS
        0xa1,0x20,0,0xe0,0xfe,0xc1,0xe8,24,   // LAPIC ID
        0xbc,0,0,2,0,0xc1,0xe0,10,0x29,0xc4, // private stack
        0x0f,0x01,0x1d,6,0x28,0,0,           // LIDT
        0xc7,5,0xf0,0,0xe0,0xfe,0xff,Byte(direct?0x11:1),0,0,
        0xfb,0xf4,0xeb,0xfd};                 // STI, HLT loop
    std::vector<Byte> isr={
        0x50,0x52,0xa1,0x20,0,0xe0,0xfe,0xc1,0xe8,22,
        0xff,0x80,0,0x36,0,0,                 // increment only our counter
        0xba,0,6,0,0,0xb8,0,1,0,0,0x66,0xef,// PM1_STS W1C power
        0xc7,5,0xb0,0,0xe0,0xfe,0,0,0,0};    // LAPIC EOI
    if(direct)isr.insert(isr.end(),{0xc7,5,0x40,0,0xc0,0xfe,0x51,0,0,0});
    isr.insert(isr.end(),{0x5a,0x58,0xcf});  // IRET
    for(auto p:{0x7200,0x9000})c.memory.write_block(p,trampoline,sizeof(trampoline));
    c.memory.write_block(0x9020,start,sizeof(start));
    c.memory.write_block(0x9200,isr.data(),isr.size());
    constexpr auto io=PcMotherboardC06::kIoApic,lap=PcMotherboardC06::kLocalApic;
    c.out_hook(0x21,1,255);c.out_hook(0xa1,1,255);
    c.out_hook(0x602,2,256);
    c.write32(lap+0x300,0x000c0609U); // start all the APs
    auto pump=[&]{
        board.run(1024);
        if (auto* bad=board.faulted_cpu())throw std::runtime_error(bad->fault->describe());
        if (c.fault)throw std::runtime_error(c.fault->describe());
    };
    for(unsigned n=0;n<8;n++)pump();
    if(board.processors_started()!=16)throw std::runtime_error("SIPI count");
    std::array<unsigned,16> counts{};
    for(unsigned i=0;i<64;++i) {
        const auto target=(i*7+15)%16;
        c.write32(io,0x22);c.write32(io+16,0x1a051);
        c.write32(io,0x23);c.write32(io+16,target<<24);
        c.write32(io,0x22);c.write32(io+16,0xa051);
        board.press_power_button();
        if(!(c.read32(io+16)&0x4000U))throw std::runtime_error("target not latched "+std::to_string(target));
        pump();pump();
        ++counts[target];
        if ((c.read32(io+16)&0x4000U) || c.in_hook(0x600,2).value_or(256)&256)
            throw std::runtime_error("stuck SCI "+std::to_string(target));
        for(unsigned j=0;j<16;j++)if(c.read32(0x3600+j*4)!=counts[j])
            throw std::runtime_error("wrong processor "+std::to_string(j));
        if(board.lapic_vector_stats()[0x51].eois!=i+1 || board.evidence().sci_irqs!=i+1)
            throw std::runtime_error("lost/extra EOI");
    }
    std::cout<<"SCI16_PASS threaded="<<threaded<<" direct="<<direct<<" vcpu=16 per_cpu=4 counters_checked=1024 ";
    board.write_pc_power(std::cout);std::cout<<std::endl;
}
int main()try{
    for(bool threaded:{false,true})for(bool direct:{false,true})test(threaded,direct);
}catch(const std::exception& e){std::cerr<<"SCI16_FAIL "<<e.what()<<std::endl;return 1;}
