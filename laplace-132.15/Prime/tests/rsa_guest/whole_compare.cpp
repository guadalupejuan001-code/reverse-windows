// Differential test of the unchanged x86 image. Check both sides of the
// guest verifier, including temporary bytes which its hash later overwrites.
#include "laplace_crypto_probe.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>
#include <iomanip>
using namespace reverse_windows::laplace_probe;
using Op=cosmic_pc::IsolatedPowerTransition;
using Power=Op::Power;
using Path=Power::Path;
using Clock=std::chrono::steady_clock;
using U64=std::uint64_t;
using Vec=std::vector<std::uint8_t>;
Vec hex(const std::string& in) {
    Vec out;
    if (in=="-") return out;
    require(in.size()%2==0,"hex length");
    for (std::size_t i=0;i<in.size();i+=2) out.push_back(std::stoul(in.substr(i,2),nullptr,16));
    return out;
}
struct Input {std::string id; unsigned verdict; Vec msg,sig,n;};
std::unique_ptr<PcMachine> load(const Input& v) {
    auto m=guest(); auto& c=m->cpu;
    require(v.n.size()==256 && v.msg.size()<4096 && v.sig.size()<=257,"input range");
    std::array<std::uint8_t,8192> fill;
    for (unsigned i=0;i<fill.size();++i) fill[i]=(i*37+v.msg.size())&255;
    c.memory.write_block(0x5e000,fill.data(),fill.size());
    c.memory.write_block(Op::code,Op::program,sizeof(Op::program));
    if (!v.msg.empty()) c.memory.write_block(0x22000,v.msg.data(),v.msg.size());
    if (!v.sig.empty()) c.memory.write_block(0x23000,v.sig.data(),v.sig.size());
    c.memory.write_block(0x24000,v.n.data(),v.n.size());
    c.eip=Op::code; c.regs[Cpu::ESP]=0x60000;
    c.regs[Cpu::EDI]=0x22000; c.regs[Cpu::ESI]=v.msg.size();
    c.regs[Cpu::EDX]=0x23000; c.regs[Cpu::ECX]=v.sig.size(); c.regs[Cpu::R8]=0x24000;
    m->enable_boot_acceleration();
    return m;
}
struct State {
    std::array<U64,16> regs{};
    U64 ip{},flags{},steps{};
    std::array<std::uint8_t,8192> stack{};
    std::array<std::uint8_t,0x4000> data{};
    explicit State(Cpu& c,U64 initial) {
        c.materialize_ether_flags();
        for(unsigned i=0;i<16;++i)regs[i]=c.regs[i];
        ip=c.eip;flags=c.eflags;steps=c.instructions-initial;
        c.memory.read_block(0x5e000,stack.data(),stack.size());
        c.memory.read_block(0x22000,data.data(),data.size());
    }
};
void same(const State& a,const State& b) {
    if (a.regs!=b.regs || a.ip!=b.ip || a.flags!=b.flags || a.steps!=b.steps ||
        a.stack!=b.stack || a.data!=b.data) {
        std::cerr<<"steps "<<a.steps<<' '<<b.steps<<std::hex<<" ip "<<a.ip<<' '<<b.ip
                 <<" flags "<<a.flags<<' '<<b.flags<<'\n';
        for (unsigned i=0;i<16;++i) if (a.regs[i]!=b.regs[i])
            std::cerr<<"reg "<<i<<" expected "<<a.regs[i]<<" got "<<b.regs[i]<<'\n';
        for (unsigned i=0;i<a.stack.size();++i) if (a.stack[i]!=b.stack[i]) {
            std::cerr<<"stack "<<0x5e000+i<<" expected "<<unsigned(a.stack[i])
                     <<" got "<<unsigned(b.stack[i])<<'\n';break;}
        throw std::runtime_error("architectural mismatch");
    }
}
void until(Cpu& c,U64 stop,U64 initial) {
    while(!c.halted && !c.fault && c.eip!=stop && c.instructions-initial<10000000) {
        const auto start=c.instructions;
        c.step();
        require(c.instructions>start,"stall");
    }
    require(!c.fault && (c.eip==stop||c.halted),"scalar limit");
}
void finished(Cpu& c,const Input& v) {
    require(c.halted&&!c.fault&&c.eip==0x10006,"verifier incomplete");
    require(c.regs[Cpu::EAX]==v.verdict,"OpenSSL verdict mismatch");
}
void guards(const Input& v) {
    auto m=load(v); auto& c=m->cpu;
    until(c,Op::entry,c.instructions);
    require(c.eip==Op::entry,"guard entry");
    Power p;
    auto decline=[&](U64 grant=Op::grant) {
        State before(c,0);
        require(!Op::apply(c,p,grant).steps,"accepted unsafe state");
        same(before,State(c,0));
    };
    decline(0);decline(50000);decline(Op::grant-1);
    for (auto bit:{Cpu::DF,Cpu::IF,Cpu::TF,0x10000U,0x20000U}) {
        c.eflags^=bit;decline();c.eflags^=bit;
    }
    for (unsigned i:{Cpu::R12,Cpu::R13,Cpu::R14,Cpu::ESP,Cpu::EBP,Cpu::EBX}) {
        c.regs[i]^=16;decline();c.regs[i]^=16;
    }
    c.enable_ci_mulsub32_hook(false);decline();c.enable_ci_mulsub32_hook(true);
    auto flip=[&](U64 a) {
        std::uint8_t x;c.memory.read_block(a,&x,1);x^=1;c.memory.write_block(a,&x,1);
    };
    for (U64 a:{Op::code+6,Op::entry,Op::exit,Op::code+sizeof(Op::program)-1,
                Op::sp+0x410,Op::sp+0x210}) {flip(a);decline();flip(a);}
    require(Op::apply(c,p,Op::grant).path==Path::Computed,"guard polluted cache");
    Power::Integer n{},s{}; n.back()=0x80000000;n[0]=3;s[0]=2;
    p.clear();
    require(p.resolve(s,n).path==Path::Computed,"cold path");
    require(p.resolve(s,n).path==Path::Reused,"reuse");
    n[13]^=1;
    require(p.resolve(s,n).path==Path::Computed,"modulus changed");
    s[12]^=1;
    require(p.resolve(s,n).path==Path::Computed,"signature changed");
    s[12]^=1;n[13]^=1;
    for (unsigned i=10;i<10+Power::capacity;++i) {s[0]=i;require(p.resolve(s,n).path==Path::Computed,"eviction");}
    s[0]=2;
    require(p.resolve(s,n).path==Path::Computed,"old entry survived eviction");
    p.clear();
    require(p.resolve(s,n).path==Path::Computed,"clear");
    require(p.resolve(n,n).path==Path::Invalid,"range");
    n[0]=2;require(p.resolve(s,n).path==Path::Invalid,"even n");
    n[0]=3;n.back()=1;require(p.resolve(s,n).path==Path::Invalid,"short n");
    std::cerr<<"GUARD_PASS architectural_rejections=21 cache_key_clear_eviction_range=pass\n";
}
void compare(const Input& v,Power& shared,bool small) {
    auto base=load(v); auto& c=base->cpu;
    auto initial=c.instructions;
    until(c,Op::entry,initial);
    State imported(c,initial);
    bool enters=!c.halted;
    auto start=c.instructions;
    if (enters) until(c,Op::exit,initial);
    auto skipped=c.instructions-start;
    State boundary(c,initial);
    until(c,UINT64_MAX,initial);finished(c,v);
    State final(c,initial);
    require(!c.ci_mulsub32_stats().hits,"reference batched");
    base.reset();
    auto run=[&](Power& p) {
        auto m=load(v);auto& cpu=m->cpu;
        U64 first=cpu.instructions;
        Op::reach_power(cpu);
        same(imported,State(cpu,first));
        require(cpu.ci_mulsub32_stats().conversion_steps()==(enters?882:0),"import coverage");
        auto before=Clock::now();
        auto r=Op::apply(cpu,p,Op::grant);
        auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-before).count();
        require(r.steps==skipped,"retirement mismatch");
        same(boundary,State(cpu,first));
        for (unsigned i=0;i<200 && !cpu.halted&&!cpu.fault;++i)m->run(PcMachine::kDefaultRunSteps);
        finished(cpu,v);same(final,State(cpu,first));
        require(!cpu.ci_mulsub32_stats().hits&&!cpu.ci_mulsub32_stats().word_steps(),"double count");
        return std::make_pair(r,ns);
    };
    Power fresh;
    const auto cold=run(fresh),hot=run(fresh),stream=run(shared);
    const auto expected=(!enters ? Path::Invalid :
      ((v.id=="zero"||v.id=="one")?Path::Identity:Path::Computed));
    require(cold.first.path==expected,"cold path mismatch");
    require(hot.first.path==(expected==Path::Computed ? Path::Reused : expected),"hot path mismatch");
    const auto& plan=cold.first.orders;
    require(!hot.first.modular_products && !hot.first.orders.reductions,"repeat work");
    require(cold.first.modular_products==plan.squares+plan.products && !plan.shared_squares,"host work");
    require(plan.squares+plan.products+plan.identities==(enters?17:0),"chain accounting");
    require(stream.first.orders.shared_squares==0||stream.first.orders.shared_squares==15,"shared tail");
    if (plan.identities==0 && enters)
        require(plan.squares==16&&plan.products==1&&plan.reductions==17,"generic cold path");
    if (v.id=="message_xor" || (v.id.size()>4 && v.id.substr(v.id.size()-4)=="_msg"))
        require(stream.first.path==Path::Reused && !v.verdict,"message was not rechecked");
    if (small) {
        auto m=load(v);auto& cpu=m->cpu;
        U64 first=cpu.instructions;
        auto r=Op::run(*m,fresh,50000);
        require(!r.steps && (!enters || cpu.ci_mulsub32_stats().products),"short slice");
        finished(cpu,v);same(final,State(cpu,first));
    }
    std::cout<<v.id<<','<<v.verdict<<','<<final.regs[0]<<','<<final.steps<<','<<skipped<<','
             <<cold.first.modular_products<<','<<hot.first.modular_products<<','
             <<(hot.first.path==Path::Reused)<<','<<(stream.first.path==Path::Reused)<<','
             <<(cold.first.path==Path::Identity)<<','<<cold.second<<','<<hot.second<<','<<small<<','<<plan.squares<<','<<plan.products<<','<<plan.identities
             <<','<<stream.first.orders.shared_squares<<','<<stream.first.modular_products<<'\n'<<std::flush;
}
int main(){
    std::string id,msg,sig,key;
    try {
        unsigned verdict,count=0;
        Power session;
        std::cout<<"case,expected,actual,steps,power_steps,cold_products,hot_products,hot_hit,stream_hit,identity,cold_ns,hot_ns,short_slice,cold_squares,cold_final_product,identity_ops,stream_shared_squares,stream_products\n";
        while (std::cin>>id>>verdict>>msg>>sig>>key) {
            Input v{id,verdict,hex(msg),hex(sig),hex(key)};
            if (!count) guards(v);
            compare(v,session,count<12);++count;
        }
        require(count && std::cin.eof(),"no data");
        std::cerr<<"WHOLE_PASS cases="<<count<<" scalar_vs_cold_hot_stream=equal\n";
    }catch (const std::exception& e){std::cerr<<id<<' '<<e.what()<<'\n';return 1;}
}
