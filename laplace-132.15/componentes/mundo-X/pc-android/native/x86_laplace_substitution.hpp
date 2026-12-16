// Included after the portable x86 decoder, inside cosmic_pc::ether_arm64.
// Compile the net register assignment, not a list of operations to replay.
// Independent of the ARM emitter. Same-width arithmetic in Z/(2^w).
struct Substitution {
  using U=std::uint64_t;
  struct Term {
    U k=0, a=0, b=0;
    unsigned x=0,y=0;
    bool add(unsigned r,U v) noexcept {
      if(!v)return true;
      if(a && x==r){a+=v;return true;}
      if(b && y==r){b+=v;return true;}
      if(!a){x=r;a=v;return true;}
      if(!b){y=r;b=v;return true;}
      return false;
    }
    bool compose(Term q,U scale) noexcept {
      k+=q.k*scale;
      return add(q.x,q.a*scale) && add(q.y,q.b*scale);
    }
    U at(const U* r) const noexcept {return k+a*r[x]+b*r[y];}
  };
  struct Output { Term v;unsigned reg; };
  U mask=0;
  Term left{},right{};
  std::array<Output,6> outputs{};
  unsigned count=0;
  bool branch=false;
  bool compile(const Block& block) noexcept {
    using I=Instruction;
    if(!block.register_only || !block.long_mode || block.repeats || block.count<3 ||
       block.writes || block.rotates || block.reads_segment ||
       block.decrement_carry_index!=Block::kNoFlagSource ||
       (block.auxiliary_index!=Block::kNoFlagSource && block.auxiliary_index!=block.flag_index))return false;
    const unsigned width=block.instructions[0].width;
    if(width!=4 && width!=8)return false;
    mask=width==4?0xffffffffu:~U(0);
    std::array<Term,16> v{};
    for(unsigned i=0;i<16;i++) v[i].add(i,1);
    unsigned writes=0,operations=0;
    for(unsigned i=0;i<block.count;++i) {
      const auto& op=block.instructions[i];
      if(op.kind==I::Conditional || op.kind==I::Jump) {
        if(i+1!=block.count)return false;
        branch=op.kind==I::Jump;
        break;
      }
      if(op.kind==I::Nop)continue;
      if(op.width!=width || op.stack_adjust || op.lhs.memory || op.lhs.immediate || op.lhs.reg>=16 ||
         op.lhs.high_byte || op.rhs.high_byte || op.rhs.segment_prefix)return false;
      const unsigned d=op.lhs.reg;
      Term h=v[d],q{};
      if(op.kind==I::Lea) {
        const auto &z=op.rhs;
        if(z.reg==Operand::kRipBase)q.k=z.immediate_value;
        else {
          q.k=U(std::int64_t(std::int32_t(z.displacement)));
          if(z.reg<16 && !q.compose(v[z.reg],1))return false;
          if(z.index!=Operand::kNoIndex && (z.index>=16 || z.scale_shift>3 ||
             !q.compose(v[z.index],U(1)<<z.scale_shift)))return false;
        }
      } else if(op.rhs.memory)return false;
      else if(op.rhs.immediate) q.k=op.rhs.immediate_value;
      else if(op.rhs.reg<16)q=v[op.rhs.reg];
      else return false;
      if(i==block.flag_index) {left=h;right=q;}
      switch(op.kind) {
        case I::Compare:case I::Test: continue;
        case I::Move:case I::Lea: h=q;break;
        case I::Add:case I::Subtract:
          if(!h.compose(q,op.kind==I::Add?1:~U(0)))return false;
          break;
        case I::Increment:++h.k;break;
        case I::Decrement:--h.k;break;
        case I::Xor:
          if(op.rhs.immediate || op.rhs.reg!=d)return false;
          h=Term{};break;
        default:return false;
      }
      v[d]=h;
      writes|=1u<<d;
      ++operations;
    }
    // A one-for-one set of moves is still ordinary translation.
    if(!operations || unsigned(__builtin_popcount(writes))>=operations)return false;
    for(;writes;writes&=writes-1) {
      const auto r=unsigned(__builtin_ctz(writes));
      if(count==outputs.size())return false;
      outputs[count++]={v[r],r};
    }
    return true;
  }
  unsigned apply(U* registers,U& lhs,U& rhs) const noexcept {
    U after[6];
    lhs=left.at(registers)&mask;
    rhs=right.at(registers)&mask;
    for(unsigned i=0;i<count;i++)after[i]=outputs[i].v.at(registers)&mask;
    for(unsigned i=0;i<count;i++)registers[outputs[i].reg]=after[i];
    return branch?2u:1u;
  }
};
