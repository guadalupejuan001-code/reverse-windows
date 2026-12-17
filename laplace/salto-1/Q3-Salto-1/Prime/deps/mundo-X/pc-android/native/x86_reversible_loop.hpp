// Included inside cosmic_pc::ether_arm64 after the portable decoder.
// The counter, flags, branch and zero extension are x86 effects, outside
// the reversible data circuit. No address, profile or expected data baked in.
class ReversibleLoop {
  using U=std::uint64_t;
  using I=Instruction;
  using Registers=std::array<U,16>;
  using Matrix=std::array<Registers,16>;
  struct Map { Matrix m{}; Registers bias{}; };
  struct Gate { I::Kind op; unsigned dst,src; bool imm; U literal; };
  std::array<Gate,Block::kMaxInstructions> gates_{};
  unsigned ng_=0, bits_=0, counter_=0, count_bits_=0, written_=0, used_=0;
  bool ready_=false;
  U mask() const noexcept {return bits_==64?UINT64_MAX:UINT32_MAX;}
  U rol(U v,unsigned r) const noexcept {
    // r is a validated immediate or a set-bit index within this word.
    if(bits_==64)return (v<<r)|(v>>((-r)&63u));
    const auto w=std::uint32_t(v);
    return std::uint32_t((w<<r)|(w>>((-r)&31u)));
  }
  // Polynomial X^r represents a rotation through r wires. Multiplication
  // in GF(2)[X]/(X^bits+1) composes all rotations of a register.
  U apply(U polynomial,U word) const noexcept {
    if(!word)return 0;
    U v=0;
    for(;polynomial;polynomial&=polynomial-1)
      v^=rol(word,unsigned(__builtin_ctzll(polynomial)));
    return v;
  }
  Map initial() const noexcept {
    Map a;
    for(unsigned i=0;i<16;++i)a.m[i][i]=1;
    for(unsigned k=0;k<ng_;++k) {
      const auto& g=gates_[k];
      const auto d=g.dst;
      if(g.op==I::Xor) {
        if(g.imm)a.bias[d]^=g.literal&mask();
        else {
          for(unsigned j=0;j<16;++j)a.m[d][j]^=a.m[g.src][j];
          a.bias[d]^=a.bias[g.src];
        }
      } else {
        for(auto& x:a.m[d])x=rol(x,unsigned(g.literal));
        a.bias[d]=rol(a.bias[d],unsigned(g.literal));
      }
    }
    return a;
  }
  // Only the submatrix of used registers is read by square and layer.
  // Reuse a disjoint scratch map instead of copying 16 complete rows.
  void square(const Map& a,Map& b) const noexcept {
    for(auto m=used_;m;m&=m-1) {
      unsigned i=unsigned(__builtin_ctz(m));
      b.bias[i]=a.bias[i];
      for(auto n=used_;n;n&=n-1)b.m[i][unsigned(__builtin_ctz(n))]=0;
      for(auto cols=used_;cols;cols&=cols-1) {
        const auto j=unsigned(__builtin_ctz(cols));
        const auto terms=a.m[i][j];
        if(!terms)continue;
        b.bias[i]^=apply(terms,a.bias[j]);
        for(auto n=used_;n;n&=n-1) {
          const auto k=unsigned(__builtin_ctz(n));
          if(a.m[j][k])b.m[i][k]^=apply(terms,a.m[j][k]);
        }
      }
    }
  }
 public:
  struct Exit {
    unsigned counter=16;
    U remaining=0;
    bool agrees(const Registers& out,unsigned outcome) const noexcept {
      return counter<out.size() && out[counter]==remaining && outcome==(remaining?2u:1u);
    }
  };
  Exit expected_exit(const Registers& tail) const noexcept {
    if(!ready_)return {};
    return {counter_,(tail[counter_]-1)&(count_bits_==32?U(UINT32_MAX):UINT64_MAX)};
  }
  bool compile(const Block& b) noexcept {
    ready_=false; ng_=written_=used_=0;
    if(!b.long_mode || !b.repeats || !b.register_only || b.rejected || b.prefix ||
       b.writes || b.reads_segment || b.count<3 || b.count>Block::kMaxInstructions ||
       b.flag_index!=b.count-2)return false;
    const auto& branch=b.instructions[b.count-1];
    const auto& sub=b.instructions[b.count-2];
    if(branch.kind!=I::Conditional || (branch.opcode&15)!=5 || sub.lhs.reg>=16 ||
       sub.lhs.memory || sub.lhs.immediate || (sub.width!=4 && sub.width!=8) ||
       (sub.kind!=I::Decrement && !(sub.kind==I::Subtract && sub.rhs.immediate &&
            sub.rhs.immediate_value==1)))return false;
    counter_=sub.lhs.reg; count_bits_=8*sub.width;
    bits_=8*b.instructions[0].width;
    if(bits_!=32 && bits_!=64)return false;
    for(unsigned k=0;k+2<b.count;++k) {
      const auto& op=b.instructions[k];
      const auto d=op.lhs.reg, s=op.rhs.reg;
      if(op.width*8!=bits_ || op.stack_adjust || d>=16 || d==counter_ ||
         op.lhs.immediate || op.lhs.memory || op.rhs.memory ||
         op.lhs.high_byte || op.rhs.high_byte || op.lhs.segment_prefix || op.rhs.segment_prefix)
        return false;
      U value=op.rhs.immediate_value;
      if(op.kind==I::Xor) {
        if(!op.rhs.immediate) {
          if(s>=16 || s==d || s==counter_)return false;
          used_|=1u<<s;
        }
      } else if(I::rotate(op.kind)) {
        if(!op.rhs.immediate || !value || value>=bits_)return false;
        if(op.kind==I::RotateRight)value=bits_-value;
      } else return false;
      gates_[ng_++]={op.kind,d,s,op.rhs.immediate,value};
      written_|=1u<<d;
    }
    used_|=written_;
    ready_=true;
    return true;
  }
  // Emit the very same data circuit for a general Clifford verifier.
  template<class Emit> void for_each_gate(Emit emit) const {
    if(!ready_)return;
    for(unsigned k=0;k<ng_;++k) {
      const auto& g=gates_[k]; const auto d=64*g.dst;
      if(g.op==I::Xor) {
        for(unsigned j=0;j<bits_;++j) {
          if(!g.imm)emit('C',64*g.src+j,d+j);
          else if((g.literal>>j)&1)emit('X',d+j,0);
        }
      } else {
        auto reverse=[&](unsigned lo,unsigned hi) {
          while(lo<hi && lo<--hi)emit('S',d+lo++,d+hi);
        };
        reverse(0,bits_); reverse(0,unsigned(g.literal));reverse(unsigned(g.literal),bits_);
      }
    }
  }
  // Work only on temporary state. The caller validates the deadline and
  // executable bytes. Each lane can have a different exit and grant.
  bool resolve(Registers* state,unsigned lanes,unsigned limit,unsigned* rounds,
               quantum_x86::Stats& work, unsigned& squares, unsigned& levels) const noexcept {
    if(!ready_ || !lanes || lanes>16 || limit<8 || !quantum_x86::Cone::get().valid)return false;
    unsigned left[16], participating=(1u<<lanes)-1;
    for(unsigned j=0;j<lanes;++j) {
      const U count=state[j][counter_]&(count_bits_==32?U(UINT32_MAX):UINT64_MAX);
      const auto r=unsigned(std::min<U>(count,limit));
      if(r<8)return false;
      rounds[j]=r;
      left[j]=r-2;  // One joint layer first, reserve the canonical tail.
    }
    const unsigned cols=unsigned(__builtin_popcount(written_));
    quantum_x86::Register<256> field;
    auto layer=[&](unsigned selected,const Map& a) {
      const unsigned active=unsigned(__builtin_popcount(selected));
      const unsigned n=active*cols*bits_;
      if(!field.begin(n))return false;
      unsigned slot=0;
      for(auto live=selected;live;live&=live-1) {
        const auto& in=state[__builtin_ctz(live)];
        for(auto m=written_;m;m&=m-1) {
          const unsigned d=unsigned(__builtin_ctz(m));
          const auto index=slot/64, shift=slot%64;
          // Compose commuting Z masks before touching the sign window.
          U flips=a.bias[d];
          for(auto src=used_;src;src&=src-1) {
            const unsigned k=unsigned(__builtin_ctz(src));
            flips^=apply(a.m[d][k],in[k]);
          }
          field.z(index,flips<<shift);
          slot+=bits_;
        }
      }
      slot=0;
      for(auto live=selected;live;live&=live-1) {
        auto& out=state[__builtin_ctz(live)];
        for(auto m=written_;m;m&=m-1) {
          out[__builtin_ctz(m)]=(field.observe(slot/64)>>(slot%64))&mask();
          slot+=bits_;
        }
      }
      work.graph(n);work.joint_graphs+=active>1;
      ++levels; return true;
    };
    auto first=initial();
    Map scratch;
    Map* power=&first;
    Map* next=&scratch;
    if(!layer(participating,*power))return false;
    for(;;) {
      unsigned selected=0,more=0;
      for(unsigned j=0;j<lanes;++j) {
        selected|=(left[j]&1)<<j;
        more|=(left[j]>>=1);
      }
      if(selected && !layer(selected,*power))return false;
      if(!more)break;
      square(*power,*next);std::swap(power,next);++squares;
    }
    for(unsigned j=0;j<lanes;++j) {
      auto& c=state[j][counter_];
      c=(c-(rounds[j]-1))&(count_bits_==32?U(UINT32_MAX):UINT64_MAX);
    }
    ++work.loop_batches;
    return true;
  }
  unsigned project(const U* in,unsigned limit,Registers& tail,quantum_x86::Stats* work=nullptr) const noexcept {
    Registers staged;
    std::copy_n(in,16,staged.begin());
    quantum_x86::Stats s;
    unsigned rounds=0,squares=0,levels=0;
    if(!resolve(&staged,1,limit,&rounds,s,squares,levels))return 0;
    tail=staged;
    if(work)work->add(s);
    return rounds;
  }
};
