#pragma once
#include <array>
#include <cstdint>
#include "product.hpp"

namespace mundo_x::laplace::montgomery {
using U=std::uint64_t;
using Block=std::array<U,8>;
enum Kind : unsigned { Multiply,Square,Eliminate,Reduce };
struct Order {
  Kind kind;
  unsigned start,rows;
  U inverse;
};
struct Registers {
  Block column;
  U low,high,multiplier;
  bool carry,overflow;
};
inline U add(U x,U y,bool& c) noexcept {
  const U z=x+y, r=z+U(c);
  c=z<x || r<z;
  return r;
}
// The 512-bit outer product is evaluated by columns. It is not correct
// to combine the two independent carry streams at an interrupt boundary.
inline bool resolve(const Order& order,const Block& m,const Block& q,
                    Block& dst,Registers& a) noexcept {
  if (!order.rows || order.start>=8 || order.rows>8-order.start) return false;
  const bool cancel=order.kind==Eliminate;
  if (cancel && m[0]*order.inverse!=UINT64_MAX) return false;
  for (unsigned j=0;j<order.rows;++j) {
    const unsigned k=order.start+j;
    auto& head=a.column[k];
    if (cancel) {
      a.multiplier=head*order.inverse;
      dst[j]=a.multiplier;
      a.carry=a.overflow=false;
    } else {
      a.multiplier=q[j];
      head=add(head,dst[j],a.overflow);
    }
    for (unsigned i=0;i<8;++i) {
      const auto product=resolve_product(a.multiplier,m[i]);
      a.low=product.low;a.high=product.high;
      auto& low=a.column[(k+i)&7];
      low=add(low,a.low,a.carry);
      if (i<7) {
        auto& high=a.column[(k+i+1)&7];
        high=add(high,a.high,a.overflow);
      }
    }
    if (!cancel) { dst[j]=head;head=0; }
    if (head) return false;
    head=add(0,0,a.carry);
    head=add(head,a.high,a.overflow);
  }
  return true;
}

using Wide=std::array<U,16>;
// For a 512-bit square, the strictly upper triangle has 28 terms. Its
// first word is never read or written. All carries are local and exact.
inline void triangle(const Block& x, Wide& words, Registers& r) noexcept {
  for (unsigned i=0;i<7;++i) {
    U carry=0;
    for (unsigned j=i+1;j<8;++j) {
      auto z=resolve_product(x[i],x[j]);
      U& t=words[i+j];
      U y=t+z.low;
      const U sum=y+carry;
      carry=z.high+U(y<t)+U(sum<y);
      t=sum;
    }
    words[i+8]=carry;
  }
  auto z=resolve_product(x[7],x[6]);
  r.low=z.low;r.high=z.high;r.multiplier=x[7];
  for(unsigned i=0;i<8;++i)r.column[i]=words[8+i];
  r.carry=r.overflow=false;
}
// Double the cross terms, add the diagonal and retain independent CF/OF.
inline void diagonal(const Block& x, Wide& words, U si,U di,Registers& r,
                     unsigned start,unsigned pairs) noexcept {
  for(unsigned i=start;i<start+pairs;++i) {
    r.multiplier=x[i];
    auto z=resolve_product(x[i],x[i]);
    if(!i) {
      z.low=add(z.low,si,r.carry);
      z.high=add(z.high,di,r.carry);
    }
    r.column[2]=words[2*i];r.column[3]=words[2*i+1];
    r.low=add(z.low,r.column[2],r.carry);
    r.low=add(r.low,r.column[2],r.overflow);
    r.high=add(z.high,r.column[3],r.carry);
    r.high=add(r.high,r.column[3],r.overflow);
    words[2*i]=r.low;words[2*i+1]=r.high;
  }
}

// A short device grant can end after any of four groups of seven
// products. Each group consumes only live architectural registers.
inline void triangle_part(unsigned part,const Block& x,Wide& v,Registers& r) noexcept {
  auto& z=r.column;
  auto term=[&](unsigned i,unsigned j,bool last=false,bool no_high=false){
    r.multiplier=x[i];
    const auto p=resolve_product(x[i],x[j]);
    r.low=p.low;r.high=p.high;
    U& lo=z[(i+j)&7];U& hi=z[(i+j+1)&7];
    lo=add(lo,p.low,r.carry);
    if(!no_high)hi=add(hi,p.high,last?r.carry:r.overflow);
  };
  if(part==0) {
    z[0]=0;r.carry=r.overflow=false;
    for(unsigned j=1;j<8;++j)z[j]=v[j];
    for(unsigned j=1;j<8;++j)term(0,j,false,j==7);
    v[1]=z[1];
  } else if(part==1) {
    z[0]=add(z[0],z[0],r.carry);
    z[0]=add(z[0],r.high,r.overflow);
    v[2]=z[2];
    for(unsigned j=2;j<=6;++j)term(1,j);
    z[1]=z[2]=0;v[3]=z[3];
    term(7,1);term(7,2,true);v[4]=z[4];
  } else if(part==2) {
    for(unsigned j=3;j<=6;++j)term(2,j);
    z[3]=z[4]=0;
    term(4,5);term(4,6);v[5]=z[5];term(5,6,true);
  } else {
    v[6]=z[6];
    for(unsigned j=4;j<=7;++j)term(3,j);
    z[5]=z[6]=0;v[7]=z[7];
    term(7,4);term(7,5);term(7,6,true);
    z[7]=0;r.carry=r.overflow=false;
  }
}
} // namespace mundo_x::laplace::montgomery
