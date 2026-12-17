// Included inside cosmic_pc::ether_arm64. An exact partial function learned
// from a previous block. The only carried state is the register input slice,
// one optional ordinary RAM observation and the terminal assignments. There
// are no host mappings, raw guest pointers or executable pointers to reuse.
struct Terminal {
  using U=std::uint64_t;
  static constexpr unsigned capacity=6;
  unsigned reads=0,writes=0;
  // Support of the function of the live-in register file. An input
  // outside this support may vary independently on every invocation.
  std::array<U,capacity> support{};
  bool memory=false,unconditional=false;
  bool infer(const Block& b) noexcept {
    using I=Instruction;
    if(!b.long_mode || b.repeats || b.count<2 || b.writes || b.reads_segment ||
       b.rotates || b.decrement_carry_index!=Block::kNoFlagSource ||
       (b.auxiliary_index!=Block::kNoFlagSource && b.auxiliary_index!=b.flag_index))return false;
    // A short reusable block must contain a genuine decision. Copying
    // one register and jumping is not an adequate reason to learn it.
    if(b.count==2 && (b.instructions[1].kind!=I::Conditional ||
        (b.instructions[0].kind!=I::Compare && b.instructions[0].kind!=I::Test)))return false;
    unsigned loads=0;
    std::array<U,16> live{};
    auto read=[&](unsigned r,U bits=~U(0)){
      if(r<16 && !(writes>>r&1)) {
        reads|=1u<<r;
        live[r]|=bits;
      }
    };
    for(unsigned i=0;i<b.count;++i) {
      const auto& q=b.instructions[i];
      if(q.kind==I::Nop)continue;
      if(q.kind==I::Conditional || q.kind==I::Jump){
        if(i+1!=b.count)return false;
        unconditional=q.kind==I::Jump;
        continue;
      }
      if(q.stack_adjust || q.lhs.segment_prefix || q.rhs.segment_prefix ||
         q.lhs.high_byte || q.rhs.high_byte || q.writes_ram())return false;
      bool copy=false;
      switch(q.kind) {
        case I::Move:case I::MoveByte:case I::MoveSignExtend:
        case I::MoveZeroExtend:case I::Lea:
          copy=q.kind!=I::MoveByte && q.width>=4;
          break;
        case I::ShiftLeft:case I::ShiftRight:case I::ShiftArithmetic:
          if(!q.rhs.immediate)read(1);
          break;
        case I::Compare:case I::Test:case I::Increment:case I::Decrement:
        case I::Add:case I::Subtract:case I::And:case I::Xor:case I::Or:
        case I::Not:case I::Negate:break;
        default:return false;
      }
      // Logical instructions set flags from the result. Bits masked by
      // AND/TEST, or forced to one by OR, cannot affect any surviving
      // output. A partial destination must also keep its untouched high
      // bits. Use full inputs whenever the operation does not prove more.
      U left=~U(0),right=~U(0);
      if(q.width==1 || q.width==2 || q.width==4 || q.width==8) {
        const U low=q.width==8?~U(0):(U(1)<<(8*q.width))-1;
        if(q.kind==I::Test || q.kind==I::Compare)left=right=low;
        if(q.rhs.immediate && (q.kind==I::Test || q.kind==I::And || q.kind==I::Or)){
          left=low & (q.kind==I::Or ? ~q.rhs.immediate_value:q.rhs.immediate_value);
          if(q.kind!=I::Test && q.width<4)left|=~low;
        }
        if(!q.lhs.memory && !q.rhs.memory && !q.rhs.immediate &&
            q.lhs.reg==q.rhs.reg && (q.kind==I::Xor || q.kind==I::Subtract ||
            q.kind==I::Compare)) {
          left=q.kind!=I::Compare && q.width<4?~low:0;
          right=0;
        }
      }
      auto operand=[&](const Operand& a,bool needed,U mask) {
        if(a.memory) {
          if(q.kind!=I::Lea)++loads;
          read(a.reg);read(a.index);
        } else if(needed && !a.immediate)read(a.reg,mask);
      };
      operand(q.lhs,!copy,left);
      operand(q.rhs,true,right);
      if(q.writes_register()){
        if(q.lhs.reg>=16 || q.lhs.memory || q.lhs.immediate)return false;
        writes|=1u<<q.lhs.reg;
      }
    }
    memory=loads!=0;
    if(loads>1 || memory==b.register_only || __builtin_popcount(reads)>int(capacity) ||
       __builtin_popcount(writes)>int(capacity))return false;
    unsigned n=0;
    for(auto m=reads;m;m&=m-1)support[n++]=live[__builtin_ctz(m)];
    return true;
  }
  struct Word {
    U address=0,physical=0,version=0;
    unsigned spec=0;
  };
  // Metadata for a deferred lookup and the first 16 instruction bytes
  // share one line. Keep the larger register snapshots off that line.
  struct alignas(64) Point {
    U rip=0;
    unsigned length=0,count=0;
    unsigned misses=0,wait=0;
    bool stored=false;
    // Only a yes/no result supplied by the matching native condition.
    bool taken=false;
    std::array<std::uint8_t,Block::kMaxBytes> bytes{};
    std::array<U,capacity> before{},after{};
    Word word;
    U left=0,right=0;
    // Two overlapping copies cover every byte in [0,n) when
    // sizeof(T) <= n <= 2*sizeof(T). Never load past the block.
    template<class T> static bool same_ends(const std::uint8_t* a,const std::uint8_t* b,unsigned n) noexcept {
      T first_a,first_b,last_a,last_b;
      std::memcpy(&first_a,a,sizeof(T));
      std::memcpy(&first_b,b,sizeof(T));
      std::memcpy(&last_a,a+(n-sizeof(T)),sizeof(T));
      std::memcpy(&last_b,b+(n-sizeof(T)),sizeof(T));
      return ((first_a^first_b)|(last_a^last_b))==0;
    }
    static bool same_code(const std::uint8_t* a,const std::uint8_t* b,unsigned n) noexcept {
      if(n>=4 && n<=8)return same_ends<std::uint32_t>(a,b,n);
      if(n>=9 && n<=16)return same_ends<U>(a,b,n);
      return std::equal(a,a+n,b);
    }
    bool identify(U origin,const std::uint8_t* code,const Block& b) noexcept {
      if(length!=b.size || rip!=origin || count!=b.count ||
         !same_code(bytes.data(),code,length)){
        stored=false; misses=0; wait=0;
        rip=origin;length=b.size;count=b.count;
        std::copy_n(code,length,bytes.data());
      }
      if(wait){--wait;return false;}
      return true;
    }
    bool matches(unsigned inputs,const U* regs) const noexcept {
      if(!stored)return false;
      unsigned k=0;
      for(auto m=inputs;m;m&=m-1)
        if(before[k++]!=regs[__builtin_ctz(m)])return false;
      return true;
    }
    bool covers(const Terminal& law,const U* regs,bool& extended) const noexcept {
      if(!stored)return false;
      unsigned k=0;
      bool changed=false;
      for(auto m=law.reads;m;m&=m-1,++k) {
        const auto delta=before[k]^regs[__builtin_ctz(m)];
        if(delta & law.support[k])return false;
        changed|=delta!=0;
      }
      extended=changed;
      return true;
    }
    static void capture(unsigned mask,const U* src,U* dst) noexcept {
      for(;mask;mask&=mask-1)*dst++=src[__builtin_ctz(mask)];
    }
    void begin(unsigned inputs,const U* regs) noexcept {
      // No useful match in a long stream of changing input: retry
      // sparsely until a validated reuse clears the backoff.
      if(stored && ++misses>=4)wait=misses>=12?511:misses>=8?127:31;
      stored=false;
      capture(inputs,regs,before.data());
      word={};
    }
    void commit(unsigned outputs,const U* regs,U l,U r,bool branch_taken=false) noexcept {
      taken=branch_taken;
      capture(outputs,regs,after.data());
      left=l;right=r;
      stored=true;
    }
    void apply(unsigned outputs,U* regs,U& l,U& r) noexcept {
      unsigned k=0;
      for(auto m=outputs;m;m&=m-1)regs[__builtin_ctz(m)]=after[k++];
      l=left;r=right;misses=0;
    }
  };
  struct Table {
    std::array<Point,512> slots{};
    Point& at(U rip) noexcept {return slots[(rip^(rip>>9)^(rip>>18))&511];}
  };
};
