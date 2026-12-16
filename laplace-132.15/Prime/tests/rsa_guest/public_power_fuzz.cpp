// Independent arithmetic reference. Public numbers only, including composite
// moduli, crafted carries, small signatures, n-1 and close quotient estimates.
#include <mundo_x/laplace/public_power.hpp>
#include <openssl/bn.h>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
using Power=mundo_x::laplace::PublicPower65537;
using Integer=Power::Integer;
using Number=std::unique_ptr<BIGNUM,decltype(&BN_free)>;
void check(bool b,const char* s){if (!b) throw std::runtime_error(s);}
Number number(const Integer& x) {
    unsigned char buf[256];
    for(unsigned i=0;i<256;++i)buf[i]=x[i/4]>>((i%4)*8);
    Number r(BN_lebin2bn(buf,256,nullptr),BN_free);
    check(!!r,"BN_lebin2bn");return r;
}
Integer limbs(const BIGNUM* bn) {
    unsigned char buf[256];
    check(BN_bn2lebinpad(bn,buf,256)==256,"BN packing");
    Integer r{};
    for(unsigned i=0;i<256;++i)r[i/4]|=std::uint32_t(buf[i])<<((i%4)*8);
    return r;
}
int main() {
    unsigned i=0;
    try {
        Power p;
        std::mt19937_64 g(0x1321102);
        std::unique_ptr<BN_CTX,decltype(&BN_CTX_free)> ctx(BN_CTX_new(),BN_CTX_free);
        auto e=number({}),y=number({});
        check(ctx!=nullptr,"BN_CTX_new");
        unsigned identities=0,reused=0,twice=0;
        for (;i<4096;++i){
            Integer n,s;
            for(auto& x:n)x=g();
            for(auto& x:s)x=g();
            n.back()|=0x80000000U;n[0]|=1U;
            switch ((i/16)%8) {
                case 0:n.back()=0x80000000U;n[62]=0xffffffffU;break;
                case 1:n.fill(0xffffffffU);break;
                case 2:n.fill(0);n.back()=0x80000000U;n.front()=1;break;
                case 3:n[63]=0xfffffffeU;n[62]=1;break;
            }
            switch(i%16) {
                case 0: case 1: case 2: s.fill(0);s[0]=i%16;break;
                case 3:s=n;--s[0];break;
                case 4:s.fill(0);s[g()%63]=1U<<(g()%32);break;
                case 5:s.fill(0xffffffffU);s[63]=0;break;
                case 6:s=n;s.back()--;break;
                default:if(!Power::valid(s,n))s.back()&=0x7fffffffU;
            }
            const auto a=number(s),m=number(n);
            auto r=p.resolve(s,n);
            const auto again=p.resolve(s,n);
            check(r.path!=Power::Path::Invalid && !again.modular_products,"dispatch");
            if (r.path==Power::Path::Identity) ++identities;
            else {check(again.path==Power::Path::Reused,"reuse"); ++reused;}
            if (r.value.additions>r.value.corrected) ++twice;
            for(unsigned exponent:{65536U,65537U}){
                check(BN_set_word(e.get(),exponent)==1,"exponent");
                check(BN_mod_exp(y.get(),a.get(),e.get(),m.get(),ctx.get())==1,"BN_mod_exp");
                auto val=limbs(y.get());
                check(val==(exponent==65536?r.value.penultimate:r.value.residue),"cold value");
                check(val==(exponent==65536?again.value.penultimate:again.value.residue),"warm value");
            }
            check(p.resolve(n,n).path==Power::Path::Invalid,"equal modulus");
        }
        std::cout<<"PUBLIC_POWER_FUZZ_PASS cases="<<i<<" openssl_powers="<<2*i
                 <<" reused="<<reused<<" identities="<<identities<<" double_add_back="<<twice
                 <<" rejected_out_of_range="<<i<<" seed=0x1321102\n";
    } catch(const std::exception& e){std::cerr<<"case "<<i<<" "<<e.what()<<"\n";return 1;}
}
