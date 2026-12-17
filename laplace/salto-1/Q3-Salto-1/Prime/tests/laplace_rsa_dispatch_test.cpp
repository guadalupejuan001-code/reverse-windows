// Compare native and guest paths on identical x86 instructions under partial
// grants. The expected answer is always produced by Cpu::step().
#include "laplace_crypto_probe.hpp"
#include <algorithm>
#include <iostream>
#include <random>

using namespace reverse_windows::laplace_probe;
namespace {
constexpr std::uint8_t image[]{
#include "rsa_probe/guest_image.inc"
};
constexpr unsigned base=0x18000, x=0x28000, y=0x30000;
struct Loop { unsigned offset, size, cost; };
constexpr Loop loops[]{{0x21,51,16},{0x100,39,11},{0x1c0,35,9}};
void step(Cpu& c) {
    require(c.step()==StepResult::Executed && !c.fault,"scalar step");
}
void compare(Cpu& a,Cpu& b, unsigned dst, unsigned src, unsigned bytes) {
    a.materialize_ether_flags(); b.materialize_ether_flags();
    require(a.regs==b.regs && a.eflags==b.eflags && a.eip==b.eip && a.cr2==b.cr2 &&
            a.instructions==b.instructions && !a.fault && !b.fault &&
            a.last_decoded_bytes()==b.last_decoded_bytes(), "architectural state");
    std::array<std::uint8_t,2048> left{},right{};
    for (const auto addr : {dst,src}) {
        a.memory.read_block(addr-8,left.data(),bytes+16);
        b.memory.read_block(addr-8,right.data(),bytes+16);
        if (left!=right) {
            const auto at=std::mismatch(left.begin(),left.end(),right.begin()).first-left.begin();
            std::cerr<<"address="<<addr<<" offset="<<at-8<<" bytes="<<bytes
                     <<" fast="<<unsigned(left[at])<<" scalar="<<unsigned(right[at])<<'\n';
            require(false,"RAM difference");
        }
    }
}
void prepare(Cpu& c,unsigned k,unsigned limbs,unsigned dst,unsigned src,unsigned q,
             const std::array<std::uint32_t,256>& input,const std::array<std::uint32_t,256>& divisor) {
    const auto loop=loops[k];
    c.memory.write_block(base,image+loop.offset,loop.size);
    if(k) c.write32(base+loop.size-6,limbs*4);
    for(const auto p:{dst,src}) {
        c.write64(p-8,0x29383e17b5df7aa1ULL);
        c.write64(p+limbs*4,0x32883e17b5df7aa1ULL);
    }
    c.memory.write_block(dst,reinterpret_cast<const std::uint8_t*>(input.data()),limbs*4);
    c.memory.write_block(src,reinterpret_cast<const std::uint8_t*>(divisor.data()),limbs*4);
    c.eip=base; c.eflags=2;
    for(unsigned i=0;i<16;++i)c.regs[i]=0x6363636300000000ULL+i;
    if(k==0) {
        c.regs[Cpu::EDX]=dst; c.regs[Cpu::EBP]=std::uint64_t(src)-dst; c.regs[Cpu::EBX]=q;
        c.regs[Cpu::R15]=limbs; c.regs[Cpu::R8]=q&1; c.regs[Cpu::R9]=q;
    } else if(k==1) {
        c.regs[Cpu::EAX]=0; c.regs[Cpu::R9]=src; c.regs[Cpu::ESI]=dst;
        c.regs[Cpu::ECX]=q; c.regs[Cpu::R10]=q;
    } else {
        c.regs[Cpu::EAX]=0; c.regs[Cpu::R13]=dst; c.regs[Cpu::EBX]=src; c.regs[Cpu::EDX]=q&1;
    }
}
unsigned run(Cpu& c,unsigned k,unsigned grant) {
    return k ? c.try_laplace_word_loop(grant) : c.try_ci_mulsub32_loop_batch(grant);
}
}
int main() {
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
    return 77;
#endif
    if (!Cpu::kCiMulSub32HookCompiled) return 77;
    auto fast=guest(), slow=guest();
    auto& a=fast->cpu;
    auto& b=slow->cpu;
    a.memory.enable_code_page_versions(true);
    b.memory.enable_code_page_versions(true);
    std::mt19937_64 rng(0x13211aULL);
    std::array<std::uint32_t,256> input{},divisor{};
    unsigned tests=0, rejects=0, batches=0, cold=0, hot=0;
    const unsigned budgets[]={0,1,8,9,10,11,15,16,17,18,21,22,23,29,30,31,32,33,47,48,49,63,64,65,511,512,4096};
    for(unsigned k=0;k<3;++k){
        const auto loop=loops[k];
        for(unsigned t=0;t<720;++t) {
            const unsigned words=2+rng()%255;
            const unsigned dst=x+(t%5==0?4096-4*(1+rng()%12):128+4*(rng()%33));
            const unsigned src=y+(t%7==0?4096-4*(1+rng()%12):64+4*(rng()%19));
            const unsigned q=t%13==0?0:t%17==0?UINT32_MAX:std::uint32_t(rng());
            for(unsigned i=0;i<words;++i) {
                input[i]=t%11==0?0:t%13==0?UINT32_MAX:rng();
                divisor[i]=t%17==0?UINT32_MAX:rng();
            }
            const bool reenter=!k && t>2 && (t%2==1);
            for(auto* c:{&a,&b}) {
                c->set_law_composer(t%2==0); c->set_laplace_rsa_only(t%2!=0);
                prepare(*c,k,words,dst,src,q,input,divisor);
                if (reenter) {
                    c->write8(base-1,0x90); c->eip=base-1; step(*c); // no prior JNE
                } else for(unsigned i=0;i<loop.cost;++i)step(*c);
            }
            const auto initial=a.instructions;
            const unsigned grant=t%3 ? budgets[t%std::size(budgets)] : unsigned(rng()%2600);
            const auto n=run(a,k,grant);
            require(n<=grant && n%loop.cost==0 && a.instructions-initial==n,"grant overflow");
            if(n){++batches; reenter?++hot:++cold;}
            if(grant<loop.cost || (k&&grant<2*loop.cost))require(n==0,"short grant");
            for(unsigned i=0;i<n;++i)step(b);
            try {compare(a,b,dst,src,words*4);}
            catch (...) {
                std::cerr<<"loop="<<k<<" iteration="<<t<<" words="<<words<<" grant="<<grant<<" retired="<<n<<'\n';
                throw;
            }
            ++tests;
        }
        // First execute an authentic iteration, then change one instruction
        // byte before dispatch. Include a change to the loop's branch itself.
        for(unsigned pos=0;pos<loop.size;++pos) {
            if(k && pos>=loop.size-6 && pos<loop.size-2)continue; // valid length parameter
            prepare(a,k,64,x,y,123,input,divisor);
            for(unsigned i=0;i<loop.cost;++i) step(a);
            if(!k)require(run(a,k,16)==16,"warmup");
            a.write8(base+pos,a.read8(base+pos)^1);
            const auto regs=a.regs;const auto count=a.instructions;
            require(!run(a,k,512) && a.regs==regs && count==a.instructions,"changed code accepted");
            ++rejects;
        }
        for(unsigned bad=0;bad<9;++bad){
            prepare(a,k,64,x,y,123,input,divisor);
            for(unsigned i=0;i<loop.cost;++i)step(a);
            if (bad==0) a.enable_ci_mulsub32_hook(false);
            if (bad==1) a.eflags|=Cpu::TF;
            if (bad==2) a.eflags|=0x10000;
            if (bad==3) a.oracle_before_step=[](Cpu&){};
            if (bad==4) a.oracle_after_step=[](Cpu&){};
            if (bad==5) a.regs[k==0?Cpu::R8:k==1?Cpu::R10:Cpu::EDX]=UINT64_MAX;
            if (bad==6) {
                if (!k) a.regs[Cpu::EBP]=4;
                if (k==1) a.regs[Cpu::R9]=x+4;
                if (k==2) a.regs[Cpu::EBX]=x+4;
            }
            if (bad==7) a.regs[k==0?Cpu::EDX:k==1?Cpu::ESI:Cpu::R13]=base;
            if (bad==8) a.regs[k==0?Cpu::EDX:k==1?Cpu::ESI:Cpu::R13]=UINT64_C(0x100000000000);
            auto regs=a.regs;const auto count=a.instructions, ip=a.eip;
            require(!run(a,k,512) && a.regs==regs && count==a.instructions && a.eip==ip,"unguarded row");
            a.enable_ci_mulsub32_hook();a.oracle_before_step={};a.oracle_after_step={};
            ++rejects;
        }
        // Resynchronize the test machines after the intentionally asymmetric rejections.
        if(k<2) { a.instructions=b.instructions=0; }
    }
    const auto& m=a.ci_mulsub32_stats();
    require(hot>0 && cold>0 && m.short_grants>0 && m.products>0 && m.corrections>0,"missing coverage");
    std::cout<<"LAPLACE_RSA_DISPATCH_PASS comparisons="<<tests<<" batches="<<batches
             <<" hot="<<hot<<" rejected="<<rejects<<" short_grants="<<m.short_grants
             <<" differences=0 over_budget=0\n";
}
