#include "pc_machine.hpp"
#include <iostream>
#include <thread>
#include <mutex>
#include <atomic>
#include <stdexcept>

// Force a second bus master into a register-only calculation. It is allowed
// to touch RAM while holding the bus, never the running CPU or its plan.
using namespace cosmic_pc;
enum class Event { None, Data, Code, Tables };
static constexpr unsigned entry=0xa000;
static void require(bool ok,const char *msg) {if(!ok)throw std::runtime_error(msg);}
static bool check(Event event) {
    PcMachine pc(16U<<20);
    pc.boot_long_mode_demo();pc.run(12000);
    auto& cpu=pc.cpu;
    require(cpu.halted&&cpu.is_long_mode(),"fixture");
    cpu.enable_page_translation_cache(true);
    cpu.set_law_composer(true);cpu.set_composer_first(true);
    cpu.enable_private_laws(true);cpu.memory.enable_code_page_versions(true);
    const std::uint8_t code[]={
        0x69,0xc0,0x0d,0x66,0x19,0x00, // imul
        0x05,0x5f,0xf3,0x6e,0x3c,      // add
        0xc1,0xc8,0x09,0xff,0xca,0x75,0xee};
    cpu.memory.write_block(entry,code,sizeof code);
    cpu.a20_enabled=true;cpu.eip=entry;cpu.halted=false;
    cpu.eflags=2;cpu.regs[Cpu::EAX]=7;cpu.regs[Cpu::EDX]=500;
    for(int i=0;i<5;++i)cpu.step();
    require(cpu.eip==entry && !cpu.fault && cpu.regs[Cpu::EDX]==499,"setup lap");
    const auto regs=cpu.regs;
    const auto flags=cpu.eflags;
    const auto steps=cpu.instructions;
    std::mutex bus;
    std::unique_lock<std::mutex> owner(bus);
    bool ended=false,changed=false;
    std::atomic<bool> ready{false};
    std::thread other([&]{
        ready.store(true,std::memory_order_release);
        while(!bus.try_lock()) std::this_thread::yield();
        if(!ended){
            std::uint8_t b=0x34;
            if(event==Event::Code)cpu.memory.write_block(entry+2,&b,1);
            if(event==Event::Data)cpu.memory.write_block(0x30000,&b,1);
            if(event==Event::Tables)cpu.memory.invalidate_page_tables();
            changed=true;
        }
        bus.unlock();
    });
    while(!ready.load(std::memory_order_acquire)) std::this_thread::yield();
    const auto n=cpu.try_memory_law_batch(1280,&owner);
    ended=true;
    const bool relocked=owner.owns_lock();
    if(relocked) owner.unlock();
    other.join();
    require(relocked,"worker returned without the bus");
    if(!changed)return false;
    if(event==Event::Tables || event==Event::Code) {
        require(!n && !cpu.private_law_steps() && cpu.private_law_conflicts()==1,"accepted stale result");
        require(cpu.eip==entry && cpu.instructions==steps && cpu.regs==regs && cpu.eflags==flags,"changed CPU on rejection");
        cpu.step();
        const auto factor=event==Event::Code?0x196634U:0x19660dU;
        require(cpu.regs[Cpu::EAX]==std::uint32_t(regs[Cpu::EAX]*factor),"stale fetch after rejection");
    } else {
        require(n==1280 && cpu.private_law_steps()==1275 && !cpu.private_law_conflicts(),"private accounting");
        std::uint32_t v=7;
        for(int i=0;i<257;++i){v=v*1664525U+1013904223U;v=(v>>9)|(v<<23);}
        require(cpu.regs[Cpu::EAX]==v && cpu.regs[Cpu::EDX]==243 && cpu.eip==entry,"wrong private result");
    }
    return true;
}
int main()try {
    for(auto e:{Event::None,Event::Data,Event::Code,Event::Tables}){
        unsigned observed=0;
        for(unsigned i=0;i<64 && observed<4;++i)observed+=check(e);
        require(observed==4,"could not force overlap");
        std::cout<<"PRIVATE_LAW_CHECK case="<<int(e)<<" overlaps="<<observed<<"\n";
    }
    std::cout<<"PRIVATE_LAW_PASS overlap=16 accepted=8 stale_rejected=8 reread=8\n";
}catch(const std::exception& ex){std::cerr<<"PRIVATE_LAW_FAIL "<<ex.what()<<std::endl;return 1;}
