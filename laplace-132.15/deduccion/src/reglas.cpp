#include <cstring>
#include "x86_ether_arm64.hpp"
#include "mundo_x/laplace/deduction.hpp"
#include <iostream>
#include <stdexcept>
#include <random>
using namespace mundo_x::laplace;
using Bytes=std::vector<std::uint8_t>;
using U=std::uint64_t;
void check(bool value,const char* what){if(!value)throw std::runtime_error(what);}
Plan decode_loop(Bytes code) {
    code.insert(code.end(),{0x83,0xe9,1,0x75});
    code.push_back(std::uint8_t(0-(code.size()+1)));
    auto b=cosmic_pc::ether_arm64::decode(code.data(),code.size(),0x9000,true);
    return Plan::compile(cosmic_pc::ether_laws::block_law(b));
}
int main() try {
    std::mt19937_64 rng(33168001);
    U states=0,logical=0,probes=0,cycles=0,reused=0,rows=0,guards=0;
    for(unsigned kind=0;kind<3;kind++){
        auto p=decode_loop(kind==0?Bytes{0x48,0x21,0xd8,0x48,0x31,0xd0,0x48,0x09,0xc3}:
                           Bytes{0x48,0x01,0xd0,0x48,0x83,0xe0,std::uint8_t(kind==1?15:63)});
        auto rule=DeducedLoop::compile(p);
        check(bool(rule),"cannot infer candidate");
        auto reject=[&](unsigned n,unsigned grant) {
            Plan::Wave w{};
            w.mask=78;w.rounds[0]=8;w.squares=2;
            for(auto& r:w.states){r[0]=rng();r[1]=2000;r[2]=4;}
            if(kind==2)w.states[15][2]=1;
            auto initial=w;
            DeducedLoop::Work cost{};
            check(!rule->resolve(w,n,grant,cost),"bad acceptance");
            check(w.states==initial.states && w.rounds==initial.rounds &&
                  w.mask==initial.mask&&w.squares==2,"partial mutation");
            ++guards;
        };
        reject(0,4096);reject(17,4096);reject(16,kind?127:31);
        if(kind==2){reject(16,2000);continue;}
        for(unsigned trial=0;trial<512;++trial){
            unsigned n=1+trial%16;
            unsigned g=trial%9?128+(rng()%5800):100000;
            Plan::Wave w{};
            for(unsigned i=0;i<n;++i){
                for(auto& reg:w.states[i])reg=rng();
                w.states[i][1]= (trial%9==0?0:128+rng()%7000) | (rng()<<32);
                if(kind && i%4==0)w.states[i][2]&=~U{15};
            }
            auto oracle=w;
            DeducedLoop::Work cost{};
            check(rule->resolve(w,n,g,cost),"not resolved");
            check(w.mask==(1u<<n)-1,"mask");
            cycles+=cost.cycles;probes+=cost.probes;rows+=cost.rows;reused+=cost.reuse;
            for(unsigned i=0;i<n;++i){
                auto& s=oracle.states[i];
                unsigned count=std::uint32_t(s[1]);
                auto rounds=std::min({g,count?count:65536u,65536u});
                check(w.rounds[i]==rounds,"iteration count");
                for(unsigned k=1;k<rounds;++k){
                    if(kind==0){s[0]=(s[0]&s[3])^s[2];s[3]|=s[0];}
                    else s[0]=(s[0]+s[2])&15;
                    s[1]=std::uint32_t(s[1]-1);
                }
                ++states;logical+=rounds-1;
            }
            check(oracle.states==w.states,"unexpected registers");
        }
    }
    for(auto code:{Bytes{0x48,0x01,0xc8,0x48,0x83,0xe0,0xf},
                   Bytes{0x48,0x89,0x07,0x48,0x21,0xd8},
                   Bytes{0x48,0x8b,0x07,0x48,0x21,0xd8}}) {
        auto p=decode_loop(code);
        check(!DeducedLoop::compile(p),"dependency should reject");++guards;
    }
    check(cycles==4352&&rows==8&&reused==511,"unexpected coverage");
    std::cout<<"REGLAS_PASS states="<<states<<" reference_iterations="<<logical<<" cycles="<<cycles
             <<" probes="<<probes<<" rows="<<rows<<" reuse="<<reused<<" guards="<<guards<<" mismatches=0\n";
    return 0;
}catch(const std::exception& e){std::cerr<<"REGLAS_FAIL "<<e.what()<<"\n";return 1;}
