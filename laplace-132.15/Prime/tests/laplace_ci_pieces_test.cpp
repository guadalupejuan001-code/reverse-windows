// Execute the exact 51-byte CI reduction loop, never a verdict. Compare
// every scheduler stop to the scalar interpreter, including after mutations.
#include "laplace_crypto_probe.hpp"
#include <random>
#include <iostream>
using namespace reverse_windows::laplace_probe;
namespace {
using U=std::uint64_t;
using W=std::uint32_t;
constexpr U base=0x190f6, dst=0x28020, src=0x30020;
constexpr std::uint8_t image[]{
#include "rsa_probe/guest_image.inc"
};
void install(Cpu& c) {
    c.memory.enable_code_page_versions(true);
    c.memory.write_block(base,image+0x21,51);
    c.write8(base-1,0x90); c.eip=base-1;
    require(c.step()==StepResult::Executed,"entry");
}
void seed(Cpu& c,unsigned count,U a,U b,U factor,U incoming) {
    c.eip=base;c.eflags=0x202;
    c.regs[Cpu::R15]=count; c.regs[Cpu::EDX]=dst; c.regs[Cpu::EBP]=src-dst;
    c.regs[Cpu::R8]=incoming>>63; c.regs[Cpu::R9]=W(incoming);
    c.regs[Cpu::EBX]=W(factor);
    c.write64(dst,a);c.write64(src,b);
}
void equal(Cpu& a,Cpu& b) {
    a.materialize_ether_flags();b.materialize_ether_flags();
    require(a.eip==b.eip&&a.regs==b.regs&&a.eflags==b.eflags&&
        a.cr2==b.cr2&&a.instructions==b.instructions&&!a.fault&&!b.fault&&
        a.last_decoded_bytes()==b.last_decoded_bytes(),"piece architectural mismatch");
    std::uint8_t x[32],y[32];
    for(U at:{dst-8,src-8}) {
        a.memory.read_block(at,x,sizeof x);b.memory.read_block(at,y,sizeof y);
        require(!std::memcmp(x,y,sizeof x),"piece memory mismatch");
    }
}
void scalar(Cpu& c,unsigned n) {
    for (unsigned i=0;i<n;++i) require(c.step()==StepResult::Executed,"reference");
}
void reject(Cpu& c,unsigned grant) {
    const auto regs=c.regs; const auto ip=c.eip,steps=c.instructions;
    const auto flags=c.eflags;
    std::uint8_t x[16],y[16];
    c.memory.read_block(dst,x,sizeof x);
    require(!c.try_ci_dispatch(grant),"guard accepted");
    c.memory.read_block(dst,y,sizeof y);
    require(regs==c.regs&&ip==c.eip&&steps==c.instructions&&flags==c.eflags&&
       !std::memcmp(x,y,sizeof x),"failed dispatch changed state");
}
}
int main() {
    if(!Cpu::kCiMulSub32HookCompiled) return 77;
    auto fast=guest(),slow=guest();
    auto& a=fast->cpu;auto& b=slow->cpu;
    install(a);install(b);
    std::mt19937_64 rng(0x13213);
    // Before any taken branch, a matching address alone is insufficient.
    seed(a,2,9,5,0xffffffff,1);seed(b,2,9,5,0xffffffff,1);
    for (unsigned i=0;i<51;++i) {
        a.write8(base+i,image[0x21+i]^1);
        reject(a,8);
        a.write8(base+i,image[0x21+i]);
    }
    require(a.try_ci_dispatch(32)==32,"cold row");
    scalar(b,32);equal(a,b);
    require(a.ci_mulsub32_stats().first_entries==1,"discovery");
    unsigned mutations=0;
    for (unsigned i=0;i<4096;++i) {
        const U x=i%7?rng():0,y=i%11?rng():UINT64_MAX;
        const U q=i%13?rng():UINT32_MAX,in=i%17?rng():UINT64_MAX;
        const unsigned grant=4+i%12, prefix=grant>=8?8:4;
        for(auto* c:{&a,&b}) seed(*c,1+i%2,x,y,q,in);
        reject(a,i%4);
        const auto first=a.instructions;
        require(a.try_ci_dispatch(grant)==prefix,"short prefix");
        scalar(b,prefix); equal(a,b);
        const auto suffix=16-prefix;
        reject(a,suffix-1);
        // Between grants an interrupt or peer may alter operands and RAM.
        // Replaying the original inputs would fail this comparison.
        if (i%3==0) {
            const U z=rng();
            for(auto* c:{&a,&b}) {
                c->write64(src,~y); c->write64(dst,~x);
                c->regs[Cpu::R8]^=z;
                c->regs[Cpu::R9]^=z;
                c->regs[Cpu::ECX]^=z;
                c->regs[Cpu::EAX]^=z;
                c->regs[Cpu::EDX]+=4;
            }
            ++mutations;
        }
        if (i<51) {
            a.write8(base+i,image[0x21+i]^1); reject(a,suffix);
            a.write8(base+i,image[0x21+i]);
            a.eflags|=Cpu::TF;reject(a,suffix);a.eflags&=~Cpu::TF;
            a.enable_ci_mulsub32_hook(false);reject(a,suffix);a.enable_ci_mulsub32_hook();
            a.oracle_before_step=[](Cpu&){};reject(a,suffix);a.oracle_before_step={};
            auto target=a.regs[Cpu::EDX];a.regs[Cpu::EDX]=base+40;reject(a,suffix);
            a.regs[Cpu::EDX]=UINT64_C(0x100000000000);reject(a,suffix);a.regs[Cpu::EDX]=target;
        }
        require(a.try_ci_dispatch(suffix)==suffix,"suffix");
        scalar(b,suffix);equal(a,b);
        require(a.instructions-first==16,"retirement");
    }
    const auto& m=a.ci_mulsub32_stats();
    require(m.prefixes==4096&&m.suffixes==4096&&m.piece_steps==65536&&m.steps==32&&m.limbs==2,"pieces counted twice");
    // The production PcMachine scheduler must reach the same operators
    // with no direct operator call and without asking for a larger grant.
    auto p=guest(),q=guest();
    install(p->cpu);install(q->cpu);p->enable_boot_acceleration();
    for(auto* c:{&p->cpu,&q->cpu})seed(*c,2,0x100000001,0xeeeeeeeeeeeeeeeeULL,5,7);
    for(unsigned grant:{4U,12U,8U,8U}) {
        const auto initial=p->cpu.instructions;
        p->run(grant);scalar(q->cpu,grant);equal(p->cpu,q->cpu);
        require(p->cpu.instructions-initial==grant,"scheduler exceeded grant");
    }
    const auto& machine=p->cpu.ci_mulsub32_stats();
    require(machine.piece_steps==32&&machine.prefixes==2&&machine.suffixes==2,"machine missed short grants");
    std::cout<<"CI_PIECES_PASS intervals="<<m.prefixes+m.suffixes<<" mutations="<<mutations
      <<" code_rejections=102 scheduler_steps="<<machine.piece_steps
      <<" piece_steps="<<m.piece_steps<<" complete_steps="<<m.steps
      <<" sub_pairs="<<m.sub_pairs<<" differences=0 over_budget=0\n";
    // Both BSWAP variants. End the scheduler slice at arbitrary word
    // boundaries and straddle RAM pages independently for input and output.
    const U ip=0x1a000;
    unsigned comparisons=0,declined=0,converted=0;
    for (unsigned variant=0;variant<2;++variant) {
        const auto bytes=image+(variant?0x300:0x2c0);
        for(unsigned trial=0;trial<480;++trial) {
            const U read=0x32000-(trial%3 ? 0 : 4*(rng()%63))+trial%4;
            const U write=0x36000-(trial%5 ? 0 : 4*(rng()%63))+trial%4;
            std::array<std::uint8_t,272> input,output;
            for(auto& v:input)v=rng();
            for(auto& v:output)v=rng();
            const unsigned count=3+rng()%62;
            const unsigned grant=trial%4 ? rng()%500 : 7*(trial%10);
            for(auto* c:{&a,&b}) {
                c->memory.write_block(ip,bytes,20);
                c->memory.write_block(read-8,input.data(),input.size());
                c->memory.write_block(write-8,output.data(),output.size());
                c->eip=ip;c->eflags=2;
                c->regs[variant?Cpu::ECX:Cpu::EAX]=read+4*(count-1);
                c->regs[variant?Cpu::EAX:Cpu::EDX]=write;
                c->regs[variant?Cpu::EBX:Cpu::R14]=write+4*count;
                scalar(*c,7);
            }
            const auto pre=a.regs;
            const auto before=a.instructions;
            const auto bad=[&]{
                const auto prior=a.regs;
                const auto n=a.try_laplace_word_loop(1000);
                if(n) std::cerr<<"variant="<<variant<<" trial="<<trial<<" guard="<<(declined%4)<<" done="<<n<<'\n';
                require(!n&&a.instructions==before&&a.eip==ip&&prior==a.regs,"unsafe conversion");
                ++declined;
            };
            if (trial<20) {
                a.write8(ip+trial,bytes[trial]^1);bad();a.write8(ip+trial,bytes[trial]);
                // Force the first read and the first write to alias even when
                // the page boundary truncates a longer scheduled extent.
                a.regs[variant?Cpu::ECX:Cpu::EAX]=write+4;bad();a.regs=pre;
                a.regs[variant?Cpu::EAX:Cpu::EDX]=ip;
                a.regs[variant?Cpu::EBX:Cpu::R14]=ip+128;bad();a.regs=pre;
                a.eflags|=Cpu::TF;bad();a.eflags&=~Cpu::TF;
            }
            // Complete spans can overlap even when this particular slice
            // has disjoint inputs. Compare those partial executions too.
            if (trial%5==0) for(auto* c:{&a,&b})
                c->regs[variant?Cpu::ECX:Cpu::EAX]=write+4*(count-1);
            const auto done=a.try_laplace_word_loop(grant);
            require(done%7==0&&done<=grant&&a.instructions-before==done,"conversion budget");
            scalar(b,done);equal(a,b);
            std::array<std::uint8_t,272> xx,yy;
            for(U at:{read-8,write-8}) {
                a.memory.read_block(at,xx.data(),xx.size());
                b.memory.read_block(at,yy.data(),yy.size());
                require(xx==yy,"conversion memory");
            }
            ++comparisons;converted+=done;
        }
    }
    require(converted>1000&&m.conversion_steps()==converted,"conversion accounting");
    std::cout<<"CONVERSION_PASS comparisons="<<comparisons<<" guarded="<<declined
        <<" steps="<<converted<<" differences=0 over_budget=0\n";
}
