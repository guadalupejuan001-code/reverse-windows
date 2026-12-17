// Included inside cosmic_pc::ether_arm64, after the portable decoder.
// Algebraic normal form for the final values of a whole straight-line
// block. A word is k XOR (a & X) XOR (b & Y) XOR (c & X & Y).
// The two variables are arbitrary 64-bit sources, optionally realigned.
// The expression does not grow when more instructions are composed.
struct BooleanProjection {
  using U=std::uint64_t;
  using I=Instruction;
  static constexpr unsigned memory_id=16, none=0xffff;
  struct Term {
    U k=0,a=0,b=0,c=0;
    unsigned x=none,y=none;
    static Term input(unsigned i) noexcept {return {0,~U(0),0,0,i*64,none};}
    void normalize() noexcept {
      if(!(b|c))y=none;
      if(!(a|c)){x=y;a=b;b=0;y=none;}
    }
    void narrow(U mask) noexcept {
      k&=mask;a&=mask;b&=mask;c&=mask;normalize();
    }
    static U source(unsigned id,const U* r,U m) noexcept {
      const auto n=id&63;
      U u=id/64==memory_id?m:r[id/64];
      return n?(u<<n)|(u>>(64-n)):u;
    }
    U value(const U* r,U m) const noexcept {
      if(x==none)return k;
      const U l=source(x,r,m);
      if(y==none)return k^(a&l);
      const U h=source(y,r,m);
      return k^(a&l)^(b&h)^(c&l&h);
    }
    void shift(bool left,unsigned n) noexcept {
      if(!n)return;
      for(auto p:{&a,&b,&c,&k})*p=left?*p<<n:*p>>n;
      for(auto p:{&x,&y})if(*p!=none)*p=(*p&~63u)|((*p+(left?n:64-n))&63);
      normalize();
    }
    // Four evaluations at compile time determine the exact truth table
    // separately at every bit position, including constants and aliases.
    static bool compose(Term& out,Term l,Term h,I::Kind op) noexcept {
      unsigned s=none,t=none;
      for(unsigned id:{l.x,l.y,h.x,h.y})if(id!=none && id!=s && id!=t) {
        if(s==none)s=id;else if(t==none)t=id;else return false;
      }
      auto point=[&](const Term& q,U x,U y){
        U p=q.x==s?x:y,r=q.y==s?x:y;
        return q.k^(q.a&p)^(q.b&r)^(q.c&p&r);
      };
      auto eval=[&](U x,U y) {
        const U u=point(l,x,y),v=point(h,x,y);
        return op==I::And?(u&v):op==I::Or?(u|v):(u^v);
      };
      U z=eval(0,0),x=eval(~U(0),0)^z,y=eval(0,~U(0))^z;
      out={z,x,y,eval(~U(0),~U(0))^z^x^y,s,t};
      out.normalize();
      return true;
    }
  };
  struct Output {Term term;unsigned reg=0;};
  std::array<Output,6> out{};
  Term left{},right{};
  Operand address{};
  unsigned count=0,width=0;
  bool direct_jump=false;
  U linear(const U* r) const noexcept {
    if(address.reg==Operand::kRipBase)return address.immediate_value;
    U v=U(std::int64_t(std::int32_t(address.displacement)));
    if(address.reg<16)v+=r[address.reg];
    if(address.index<16)v+=r[address.index]<<address.scale_shift;
    return v;
  }
  bool compile(const Block& block) noexcept {
    if(!block.long_mode || block.repeats || block.count<3 || block.writes ||
       block.reads_segment || block.rotates || block.decrement_carry_index!=Block::kNoFlagSource ||
       (block.auxiliary_index!=Block::kNoFlagSource && block.auxiliary_index!=block.flag_index))return false;
    unsigned writes=0,operations=0,logical=0;
    std::array<Term,16> v{};
    for(unsigned i=0;i<16;++i)v[i]=Term::input(i);
    for(unsigned i=0;i<block.count;++i) {
      const auto& op=block.instructions[i];
      if(op.kind==I::Nop)continue;
      if(op.kind==I::Conditional || op.kind==I::Jump) {
        if(i+1!=block.count)return false;
        direct_jump=op.kind==I::Jump;break;
      }
      if(op.stack_adjust || op.lhs.memory || op.lhs.immediate || op.lhs.reg>=16 ||
         op.lhs.high_byte || op.rhs.high_byte || op.lhs.segment_prefix || op.rhs.segment_prefix)return false;
      const unsigned w=op.width,d=op.lhs.reg;
      if(w!=8 && w!=4 && !((w==1 || w==2) &&
          (op.kind==I::MoveZeroExtend || op.kind==I::Test || op.kind==I::Compare)))return false;
      U mask=w==8?~U(0):(U(1)<<(w*8))-1;
      Term l=v[d],h{};
      if(op.rhs.memory) {
        // A single leading read. Never hoist past a register assignment.
        if(i || (op.kind!=I::Move && op.kind!=I::MoveZeroExtend) ||
           op.rhs.reg>Operand::kRipBase || op.rhs.index>Operand::kNoIndex ||
           op.rhs.scale_shift>3)return false;
        address=op.rhs;width=w;h=Term::input(memory_id);
      } else if(op.rhs.immediate)h.k=op.rhs.immediate_value;
      else if(op.rhs.reg<16)h=v[op.rhs.reg];
      else return false;
      h.narrow(mask);l.narrow(mask);
      if(block.flag_width && i==block.flag_index){left=l;right=h;}
      switch(op.kind) {
        case I::Move:case I::MoveZeroExtend:l=h;break;
        case I::Not:l.k^=mask;++logical;break;
        case I::And:case I::Xor:case I::Or:
          if(!Term::compose(l,l,h,op.kind))return false;
          ++logical;break;
        case I::ShiftLeft:case I::ShiftRight:
          if(!op.rhs.immediate || !(h.k&(w*8-1)))return false;
          l.shift(op.kind==I::ShiftLeft,unsigned(h.k)&(w*8-1));
          l.narrow(mask);++logical;break;
        case I::Compare:case I::Test:continue;
        default:return false;
      }
      v[d]=l;writes|=1u<<d;++operations;
    }
    if(!logical || !writes || bool(width)==block.register_only ||
       unsigned(__builtin_popcount(writes))>=operations)return false;
    for(;writes;writes&=writes-1) {
      unsigned r=unsigned(__builtin_ctz(writes));
      if(count>=out.size())return false;
      out[count++]={v[r],r};
    }
    return true;
  }
  unsigned apply(U* r,U& lhs,U& rhs,U loaded=0) const noexcept {
    U result[6];
    lhs=left.value(r,loaded);rhs=right.value(r,loaded);
    for(unsigned i=0;i<count;++i)result[i]=out[i].term.value(r,loaded);
    for(unsigned i=0;i<count;++i)r[out[i].reg]=result[i];
    return direct_jump?2u:1u;
  }
};
