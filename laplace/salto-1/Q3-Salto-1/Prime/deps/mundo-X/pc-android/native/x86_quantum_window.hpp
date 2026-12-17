#pragma once
#include <cstdint>

namespace cosmic_pc::quantum_x86 {
// Symbolic byte transfer. The live bound, addresses and value are independent
// of any particular guest. The byte temporary is dead at loop entry.
struct ByteWindow {
  unsigned index=16, bound=16, temporary=16, dst=16, src=16;
  std::uint8_t value=0;
  bool copy=false;
  unsigned cost() const noexcept {return copy?5:4;}

  // Accepted grammar: [MOVZX tmp32, byte [base+i]]; MOV [base+i], tmp8/imm8;
  // ADD i64,1; CMP i64,end64; JB head. No high-byte aliases or implicit bases.
  bool decode(const std::uint8_t* code,unsigned size) noexcept {
    *this=ByteWindow{};
    if(!code || size<13 || size>24)return false;
    unsigned end=size;
    if(code[size-2]==0x72 && code[size-1]==256-size)end-=2;
    else if(code[size-6]==0x0f && code[size-5]==0x82 && code[size-4]==256-size &&
            code[size-3]==255 && code[size-2]==255 && code[size-1]==255)end-=6;
    else return false;
    if(end<11)return false;
    end-=7;
    const auto* tail=code+end;
    if((tail[0]&0xfe)!=0x48 || tail[1]!=0x83 || (tail[2]&0xf8)!=0xc0 || tail[3]!=1 ||
       (tail[4]&0xfa)!=0x48 || (tail[5]!=0x39 && tail[5]!=0x3b) || tail[6]<0xc0)return false;
    index=(tail[2]&7)+8*(tail[0]&1);
    const auto rm=(tail[6]&7)+8*(tail[4]&1);
    const auto reg=((tail[6]>>3)&7)+2*(tail[4]&4);
    bound=tail[5]==0x39 ? reg : rm;
    if(index==bound || index!=unsigned(tail[5]==0x39 ? rm : reg))return false;
    unsigned p=0;
    auto rex=[&]()->unsigned {
      return p<end && (code[p]&0xf0)==0x40 ? code[p++] : 0;
    };
    auto address=[&](unsigned prefix,unsigned& base,unsigned& data) {
      if(end-p<2)return false;
      unsigned m=code[p++],sib=code[p++];
      if((m&0xc7)!=4 || sib>=64 || (sib&7)==5)return false;
      const unsigned b=(sib&7)+8*(prefix&1),i=((sib>>3)&7)+4*(prefix&2);
      if(i==4 || (b==index)==(i==index))return false;
      base=b==index ? i : b;
      data=((m>>3)&7)+2*(prefix&4);
      return true;
    };
    unsigned prefix=rex();
    if(end-p>=2 && code[p]==0x0f && code[p+1]==0xb6) {
      p+=2;copy=true;
      if((prefix&8) || !address(prefix,src,temporary) || temporary==index ||
         temporary==bound || temporary==src)return false;
      prefix=rex();
    }
    unsigned data=0;
    if(p>=end || code[p++]!=(copy?0x88:0xc6) || !address(prefix,dst,data))return false;
    if(copy)return p==end && data==temporary && (prefix || data<4) && temporary!=dst;
    if(data || p+1!=end)return false;
    value=code[p];
    return true;
  }
};
} // namespace cosmic_pc::quantum_x86
