// Same source and same guest binary for both builds. No direct call to the
// arithmetic helpers. Validate the complete PKCS#1 verifier in guest mode.
#include "laplace_crypto_probe.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
using namespace reverse_windows::laplace_probe;
using Clock=std::chrono::steady_clock;
using BytesVec=std::vector<std::uint8_t>;
BytesVec hex(const std::string& in) {
    BytesVec out;
    if(in=="-")return out;
    require(in.size()%2==0,"hex length");
    for(std::size_t i=0;i<in.size();i+=2)out.push_back(std::stoul(in.substr(i,2),nullptr,16));
    return out;
}
struct State {
    std::array<std::uint64_t,16> regs;
    std::uint64_t ip,flags,retired,ns,sub_words;
    std::array<std::uint8_t,8192> stack;
    std::array<std::uint8_t,0x4000> data;
};
State run(const BytesVec& msg,const BytesVec& sig,const BytesVec& key,unsigned mode) {
    static constexpr std::uint8_t image[]{
#include "rsa_probe/guest_image.inc"
    };
    auto m=guest(); auto& c=m->cpu;
    require(key.size()==256 && msg.size()<4096 && sig.size()<=257,"input range");
    c.memory.write_block(0x10000,image,sizeof(image));
    if(msg.size())c.memory.write_block(0x22000,msg.data(),msg.size());
    if(sig.size())c.memory.write_block(0x23000,sig.data(),sig.size());
    c.memory.write_block(0x24000,key.data(),key.size());
    c.eip=0x10000; c.regs[Cpu::ESP]=0x60000;
    c.regs[Cpu::EDI]=0x22000; c.regs[Cpu::ESI]=msg.size();
    c.regs[Cpu::EDX]=0x23000; c.regs[Cpu::ECX]=sig.size(); c.regs[Cpu::R8]=0x24000;
    if(mode) m->enable_boot_acceleration();
    const auto initial=c.instructions;
    auto start=Clock::now();
    while(!c.halted && !c.fault && c.instructions-initial<10000000) {
        const auto old=c.instructions;
        if(mode) m->run(mode==1?PcMachine::kDefaultRunSteps:mode);
        else c.step();
        if(old==c.instructions)break;
    }
    auto stop=Clock::now();
    require(c.halted&&!c.fault&&c.eip==0x10006,"verifier incomplete");
    c.materialize_ether_flags();
    State s{};
    for(unsigned i=0;i<16;++i)s.regs[i]=c.regs[i];
    s.ip=c.eip; s.flags=c.eflags; s.retired=c.instructions-initial;
    s.ns=std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count();
    s.sub_words=c.ci_mulsub32_stats().laplace_limbs;
    c.memory.read_block(0x5e000,s.stack.data(),s.stack.size());
    c.memory.read_block(0x22000,s.data.data(),s.data.size());
    return s;
}
void same(const State& a,const State& b) {
    require(a.ip==b.ip && a.flags==b.flags && a.regs==b.regs,"architectural mismatch");
    require(a.retired==b.retired && a.data==b.data && a.stack==b.stack,"steps or guest RAM mismatch");
}
int main(int argc,char** argv){
    try {
        if(argc==2 && std::string(argv[1])=="bench"){
            const auto t0=Clock::now();
            const auto r=rsa_verify_suite();
            const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t0).count();
            std::cout<<elapsed<<' '<<r.retired<<' '<<r.accepted<<' '<<r.rejected<<' '<<r.limbs<<'\n';
            return 0;
        }
        std::string id,m,s,k;
        unsigned expected,n=0;
        std::cout<<"case,expected,actual,steps,fast_ns,scalar_ns,laplace_reduction_limbs,small_grant\n";
        while(std::cin>>id>>expected>>m>>s>>k){
            const auto msg=hex(m),sig=hex(s),key=hex(k);
            const auto fast=run(msg,sig,key,1);
            require(fast.regs[Cpu::EAX]==expected,"OpenSSL verdict mismatch");
            const auto scalar=run(msg,sig,key,0);
            same(fast,scalar);
            require(!scalar.sub_words,"scalar reference accelerated");
            unsigned grant=0;
            if(n<8){
                constexpr unsigned limits[]{16,17,22,31,32,47,63,512};
                grant=limits[n];
                same(scalar,run(msg,sig,key,grant));
            }
            std::cout<<id<<','<<expected<<','<<fast.regs[Cpu::EAX]<<','<<fast.retired<<','<<fast.ns<<','
                     <<scalar.ns<<','<<fast.sub_words<<','<<grant<<'\n'<<std::flush;
            ++n;
        }
        require(n!=0 && std::cin.eof(),"no fixtures");
    } catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
