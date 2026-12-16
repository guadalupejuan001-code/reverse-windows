// Build once per source tree. PREVIOUS hides only counters absent in the old tree.
#include "pc_machine.hpp"
#include "c06_motherboard.hpp"
#include <array>
#include <ctime>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>

namespace {
using Cpu = cosmic_pc::Cpu;
using Board = reverse_windows::PcMotherboardC06;
using U = std::uint64_t;
using Registers = std::array<U,16>;
constexpr unsigned head=0x9000;
constexpr std::uint8_t loop[]={
    0x48,0x21,0xd8,       // AND RAX,RBX
    0x48,0x31,0xf3,       // XOR RBX,RSI
    0x48,0x31,0xc3,       // XOR RBX,RAX
    0x48,0x31,0xd6,       // XOR RSI,RDX
    0x48,0x31,0xc6,       // XOR RSI,RAX
    0x48,0x31,0xf0,       // XOR RAX,RSI
    0x48,0x83,0xe9,0x01,  // SUB RCX,1
    0x75,0xe8,0xf4        // JNZ head / HLT
};
void need(bool ok,const char* why) { if(!ok)throw std::runtime_error(why); }
U process_ns() {
    timespec t{};
    need(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t),"clock_gettime");
    return U(t.tv_sec)*1000000000+t.tv_nsec;
}
Registers oracle(Registers x) {
    auto& a=x[Cpu::EAX];auto& b=x[Cpu::EBX];auto& c=x[Cpu::ESI];
    for(auto& k=x[Cpu::ECX]; k; --k) {
        a&=b; b^=c; b^=a; c^=x[Cpu::EDX]; c^=a; a^=c;
    }
    return x;
}
}
int main(int argc,char** argv) try {
    const U seed=argc>1?std::stoull(argv[1]):336619;
    const U n=argc>2?std::stoull(argv[2]):192;
    constexpr unsigned warm=4;
    need(n>=1 && n<=4096,"samples must be 1..4096");
    std::mt19937_64 rng(seed);
    cosmic_pc::PcMachine pc(4U<<20);
    pc.boot_long_mode_demo();pc.run(4000);
    auto& c=pc.cpu;
    need(c.halted && !c.fault && c.is_long_mode(),"guest boot");
    c.use_windows_x64_profile();
    Board board(pc,nullptr,{},0,{},nullptr,{1,1});
    board.set_law_composer(true,true);
    board.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    board.enable_laplace_circuit(true);
    pc.enable_boot_acceleration();
    c.enable_page_translation_cache();
    c.memory.enable_code_page_versions(true);
    need(c.laplace_connected() && !pc.disabled_batches(),"acceleration unavailable");
    c.memory.write_block(head,loop,sizeof loop);
    std::set<std::array<U,4>> used;
    U ns=0,steps=0,dispatches=0,ordered=0,composed=0;
    U decoded=0,deduced=0,reused=0,tables=0,warm_tables=0;
    U signature=14695981039346656037ULL;
    const auto mix=[&](U word) { signature=(signature^word)*1099511628211ULL; };
    for(unsigned i=0;i<warm+n;++i) {
        Registers input;
        for(auto& x:input)x=rng();
        input[Cpu::ECX]=2048+rng()%2048;
        need(used.insert({input[Cpu::EAX],input[Cpu::EBX],input[Cpu::ESI],input[Cpu::EDX]}).second,"duplicate operands");
        const unsigned budget=unsigned(input[Cpu::ECX]*8+1);
        c.eflags=2;c.regs=input;c.eip=head;c.halted=false;
        const U from=c.instructions;
        const U h0=pc.boot_acceleration().host_dispatches;
        const auto before=c.evolution_stats();
        const U d0=c.state_vector_interpreter_stats().decoded_steps;
        const U start=process_ns();
        pc.run(budget);
        const U elapsed=process_ns()-start;
        const auto& after=c.evolution_stats();
        const U work=c.instructions-from;
        need(!c.fault && c.halted && c.eip==head+sizeof loop && work==budget,"guest retirement");
        need(c.regs==oracle(input) && (c.eflags&0x8d5)==0x44,"guest oracle");
        if(i<warm) {
#ifndef PREVIOUS
            warm_tables+=after.deduced_tables-before.deduced_tables;
#endif
            continue;
        }
        decoded+=c.state_vector_interpreter_stats().decoded_steps-d0;
        ns+=elapsed; steps+=work;
        dispatches+=pc.boot_acceleration().host_dispatches-h0;
        ordered+=after.ordered_register_steps-before.ordered_register_steps;
        composed+=after.composed_steps-before.composed_steps;
#ifndef PREVIOUS
        deduced+=after.deduced_steps-before.deduced_steps;
        reused+=after.deduced_reuses-before.deduced_reuses;
        tables+=after.deduced_tables-before.deduced_tables;
#endif
        for(U r:c.regs)mix(r);
        mix(c.eflags);mix(c.eip);mix(work);
    }
    std::cout<<"CPU_COST seed="<<seed<<" samples="<<n<<" steps="<<steps<<" signature="<<signature
             <<" cpu_ns="<<ns<<" dispatches="<<dispatches<<" ordered="<<ordered<<" decoded="<<decoded
             <<" composed="<<composed<<" warm_tables="<<warm_tables
             <<" deduced="<<deduced<<" reuses="<<reused<<" tables="<<tables<<'\n';
    need(dispatches<steps && ns,"missing batch acceleration");
#ifdef PREVIOUS
    // The adaptive scheduler may shift work between the original circuit
    // and the decoded-register batch. Both are genuine production paths.
    need(ordered+decoded>steps*9/10 && ordered+decoded<=steps,"missing previous acceleration");
#else
    need(warm_tables && deduced>steps*9/10 && reused && deduced<=steps,"missing learned acceleration or reuse");
#endif
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"CPU_COST_FAIL "<<e.what()<<'\n';
    return 1;
}
