// Independent, offline verification with OpenSSL big numbers. No guest
// image required. Run once for native multiply and again for 32-bit limbs.
#include "mundo_x/laplace/ci_public_power.hpp"
#include <openssl/bn.h>
#include <stdexcept>
#include <memory>
#include <iostream>
#include <random>
#include <cstring>
using Plan=mundo_x::laplace::CiPower65537;
using Value=Plan::Value;
using U=Plan::U;
using Number=std::unique_ptr<BIGNUM,decltype(&BN_free)>;
Number number(){Number z(BN_new(),BN_free);if(!z)throw std::bad_alloc();return z;}
void ok(bool v){if(!v)throw std::runtime_error("oracle mismatch");}
Value words(const Number& v,unsigned n) {
  Value out{};
  ok(BN_bn2lebinpad(v.get(),reinterpret_cast<unsigned char*>(out.data()),n*8)==int(n*8));return out;
}
int main(){
 try {
  std::mt19937_64 gen(0x1321401);
  std::unique_ptr<BN_CTX,decltype(&BN_CTX_free)> ctx(BN_CTX_new(),BN_CTX_free);
  if(!ctx)throw std::bad_alloc();
  auto n=number(),base=number(),r=number(),x=number(),z=number(),v=number(),one=number();
  unsigned seen=0,invalid=0;
  for(unsigned len:{32u,48u,64u})for(unsigned j=0;j<512;++j) {
    Value m{},seed{};
    for(unsigned i=0;i<len;++i){m[i]=gen();seed[i]=gen();}
    if(!j)m.fill(0),m[0]=1;
    if(j==1)for(unsigned i=0;i<len;++i)m[i]=UINT64_MAX;
    m[len-1]|=U(1)<<63;m[0]|=1;
    U inv=1;for(int i=0;i<6;++i)inv*=2-inv*m[0];inv=U(0)-inv;
    ok(BN_lebin2bn(reinterpret_cast<unsigned char*>(m.data()),len*8,n.get()));
    ok(BN_lebin2bn(reinterpret_cast<unsigned char*>(seed.data()),len*8,base.get()));
    if(j%32==0)BN_zero(base.get());
    if(j%32==1)ok(BN_one(base.get()));
    if(j%32==2)ok(BN_copy(base.get(),n.get())&&BN_sub_word(base.get(),1));
    BN_zero(r.get());ok(BN_set_bit(r.get(),len*64));
    ok(BN_nnmod(one.get(),r.get(),n.get(),ctx.get()));
    ok(BN_mod_mul(x.get(),r.get(),base.get(),n.get(),ctx.get()));
    auto a=words(x,len),unit=words(one,len);
    Plan::Chain chain;
    ok(Plan::compute(len,65537,inv,m,unit,a,chain));
    ok(BN_copy(z.get(),base.get()));
    for(unsigned i=0;i<18;++i) {
      if(i==17)ok(BN_mod_mul(z.get(),z.get(),base.get(),n.get(),ctx.get()));
      else if(i)ok(BN_mod_sqr(z.get(),z.get(),n.get(),ctx.get()));
      ok(BN_mod_mul(v.get(),z.get(),r.get(),n.get(),ctx.get()));
      ok(words(v,len)==chain[i]);++seen;
    }
    auto bad=unit;bad[len/2]^=1;
    ok(!Plan::compute(len,3,inv,m,unit,a,chain));
    ok(!Plan::compute(len,65537,inv^1,m,unit,a,chain));
    ok(!Plan::compute(len,65537,inv,m,bad,a,chain));
    ok(!Plan::compute(len,65537,inv,m,unit,m,chain));
    ok(!Plan::compute(len+1,65537,inv,m,unit,a,chain));invalid+=5;
  }
  std::cout<<"CI_POWER_ORACLE_PASS inputs="<<seen/18<<" intermediate="<<seen<<" invalid="<<invalid
           <<" mismatch=0"<<std::endl;
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
