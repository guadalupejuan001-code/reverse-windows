// Same binary interface for both revisions. Every timed entry is new.
// Include all observable witnesses in the untimed digest, not just s^e % n.
#include <mundo_x/laplace/public_power.hpp>
#include <iostream>
#include <random>
#include <chrono>
#include <string>
#include <vector>
#include <stdexcept>
using Power=mundo_x::laplace::PublicPower65537;
using I=Power::Integer;
using U=std::uint64_t;
using W=std::uint32_t;
static void check(bool ok) { if (!ok) throw std::logic_error("native-order invariant"); }
struct Input {I s,n;};
I partner(const I& n,const I& s) {
    I z;
    U borrow=0;
    for(unsigned i=0;i<64;++i) {
        const U t=U(n[i])-s[i]-borrow;
        z[i]=W(t);borrow=t>>63;
    }
    check(!borrow);
    return z;
}
int main(int argc,char** argv) {
    const bool pairs=argc==2&&std::string(argv[1])=="paired";
    std::mt19937_64 g(1321301);
    std::vector<Input> data;
    for (unsigned k=0;k<128;++k) {
        I s,n;
        for(auto& x:n)x=g();
        for(auto& x:s)x=g();
        n[0]|=1;n[63]|=1U<<31;s[63]&=0x7fffffff;
        data.push_back({s,n});
        if (pairs) data.push_back({partner(n,s),n});
    }
    std::vector<Power::Result> result(data.size());
    Power session;
    const auto begin=std::chrono::steady_clock::now();
    for (unsigned k=0;k<data.size();++k)
        result[k]=session.resolve(data[k].s,data[k].n);
    const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now()-begin).count();
    U digest=14695981039346656037ULL;
    auto mix=[&](U w){digest=(digest^w)*1099511628211ULL;};
    unsigned products=0,skips=0;
    for (unsigned k=0;k<result.size();++k) {
        const auto& r=result[k];
        check(r.path==Power::Path::Computed);
        const auto& v=r.value;
        for(auto x:v.penultimate)mix(x);
        for(auto x:v.residue)mix(x);
        mix(v.difference);mix(v.carry);mix(v.borrow);mix(v.old_word);mix(v.high);
        mix(v.rows);mix(v.corrected);mix(v.additions);mix(v.last_subtracted);mix(v.last_corrected);
        products+=r.modular_products;
        if(pairs&&(k&1)) {
            check(result[k-1].value.penultimate==v.penultimate);
            check(partner(data[k].n,result[k-1].value.residue)==v.residue);
        }
#ifndef PRIOR
        const auto& o=r.orders;
        const auto same=pairs&&(k&1);
        check(o.shared_squares==(same?15:0)&&o.squares==(same?1:16)&&o.products==1);
        check(o.reductions==r.modular_products&&o.squares+o.products==r.modular_products);
        check(o.subtractions<=v.rows&&o.corrections<=v.additions);
        skips+=o.shared_squares;
#endif
    }
    std::cout<<ns<<' '<<data.size()<<' '<<products<<' '<<skips<<' '<<digest<<'\n';
}
