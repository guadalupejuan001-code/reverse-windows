#pragma once
#include "x86_quantum_alu.hpp"
#include "x86_retirement_family.hpp"
#include <chrono>

namespace cosmic_pc::quantum_x86 {
// The portable register decoder terminates before ADC/SBB. This strictly
// smaller decoder keeps carry as a wire inside a register-only data path.
// The independent counter controls the horizon. project() can fold the data
// rounds after an exact finite-difference proof. execute() is the Q3 fallback.
class CarryLoop {
  using Regs=std::array<Word,16>;
  using Clock=std::chrono::steady_clock;
  struct Gate {Word mask,constant; unsigned dst,src,op;};
  static constexpr unsigned immediate=16;
  Gate gates_[15];
  unsigned data_=0,count_=0,counter_=0;
  Word counter_mask_=0;
 public:
  bool compile(const std::uint8_t* bytes,unsigned n) noexcept {
    count_=data_=0;
    if(!bytes || n<9 || n>64)return false;
    unsigned pos=0,k=0;
    while(pos<n) {
      if((n-pos==2 && bytes[pos]==0x75 && bytes[pos+1]==256-n) ||
         (n-pos==6 && bytes[pos]==0x0f && bytes[pos+1]==0x85 &&
          bytes[pos+2]==256-n && bytes[pos+3]==255 &&
          bytes[pos+4]==255 && bytes[pos+5]==255))break;
      if(k==15)return false;
      const unsigned rex=(bytes[pos]&0xf0)==0x40 ? bytes[pos++] : 0;
      if(n-pos<2)return false;
      const auto opcode=bytes[pos++],modrm=bytes[pos++];
      if(modrm<0xc0)return false;
      const Word mask=(rex&8)?UINT64_MAX:Word(UINT32_MAX);
      const unsigned group=(modrm>>3)&7, rm=(modrm&7)+8*(rex&1);
      const unsigned reg=group+((rex&4)?8:0);
      if(opcode==0x83) {
        if(pos==n || (rex&4))return false;
        const Word value=Word(std::int8_t(bytes[pos++]))&mask;
        gates_[k++]={mask,value,rm,immediate,group};
      } else if(opcode<0x40 && ((opcode&7)==1 || (opcode&7)==3)) {
        const bool rev=opcode&2;
        gates_[k++]={mask,0,rev?reg:rm,rev?rm:reg,unsigned(opcode>>3)};
      } else return false;
    }
    if(pos==n || k<3)return false;
    const bool compare=gates_[k-1].op==7;
    const unsigned data=k-1-unsigned(compare);
    if(data<2)return false;
    const auto& sub=gates_[data];
    if(sub.op!=5 || sub.src!=immediate || sub.constant!=1)return false;
    if(compare) {
      const auto& cmp=gates_[k-1];
      if(cmp.src!=immediate || cmp.constant || cmp.dst!=sub.dst || cmp.mask!=sub.mask)return false;
    }
    bool carry=false;
    for(unsigned i=0;i<data;++i) {
      const auto& g=gates_[i];
      if(g.dst==sub.dst || g.src==sub.dst)return false;
      if(g.op==2 || g.op==3) {
        if(!i)return false;  // No dependence on flags at the beginning of a round.
        carry=true;
      }
    }
    if(!carry)return false;
    data_=data; counter_=sub.dst;counter_mask_=sub.mask;count_=k+1;
    return true;
  }
  unsigned count() const noexcept {return count_;}
#include "x86_salto.inc"
  // Only local temporaries until the deadline is checked. One ordinary
  // x86 iteration reconstructs all flags, the branch, and the precise IP.
  unsigned execute(Regs& regs,unsigned budget,Clock::time_point deadline,Stats& total) const noexcept {
    if(!count_ || !Cone::get().valid)return 0;
    const Word left=regs[counter_]&counter_mask_;
    const auto rounds=unsigned(std::min<Word>(left,budget/count_));
    if(rounds<8)return 0;
    auto staged=regs;
    Stats work;
    const bool timed=deadline!=Clock::time_point::max();
    for(unsigned r=0;r<rounds-1;++r) {
      if(timed && !(r&31) && Clock::now()>=deadline)return 0;
      bool carry=false;
      for(unsigned i=0;i<data_;++i) {
        const auto& g=gates_[i];
        const Word b=g.src==immediate?g.constant:staged[g.src]&g.mask;
        const auto answer=fused(g.op,staged[g.dst]&g.mask,b,carry,g.mask==UINT64_MAX?64:32,
                                g.mask,work);
        carry=answer.carry;
        if(g.op!=7)staged[g.dst]=answer.value;
      }
    }
    if(timed && Clock::now()>=deadline)return 0;
    staged[counter_]=left-(rounds-1);
    regs=staged;
    work.carry_batches=1;
    work.carry_steps=Word(rounds-1)*count_;
    work.carry_data=Word(rounds-1)*data_;
    total.add(work);
    return rounds-1;
  }
  template<class Ledger>
  void account(Ledger& ledger,unsigned done) const noexcept {
    for(unsigned i=0;i+1<count_;++i)ledger.note(retirement::alu(gates_[i].op),done);
    ledger.note(retirement::Family::Control,done);
  }
};
} // namespace cosmic_pc::quantum_x86
