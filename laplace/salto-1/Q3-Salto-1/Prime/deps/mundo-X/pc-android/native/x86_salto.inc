// Part of CarryLoop. The input has already passed the register-only decoder,
// countdown and exact JNZ checks. A return of zero leaves state untouched.
#if defined(__SIZEOF_INT128__)
 private:
  using Wide = unsigned __int128;
  static constexpr unsigned max_pairs=6;

  // C(n,k) in Z/(2^128). Track powers of two separately. Reducing a
  // numerator modulo 2^128 and then performing ordinary division loses bits.
  static constexpr Wide inverse_odd(Wide x) noexcept {
    Wide y=1;
    for(unsigned i=0;i<7;++i)y*=Wide(2)-x*y;
    return y;
  }
  struct Choose {
    Wide odd=1;
    unsigned twos=0;
    Wide next(unsigned n,unsigned k) noexcept {
      // 1 <= k <= 6 <= n. The valuation never exceeds 31 here.
      const unsigned top=n-k+1;
      const unsigned a=unsigned(__builtin_ctz(top)), b=unsigned(__builtin_ctz(k));
      twos=twos+a-b;
      odd*=top>>a;
      const unsigned divisor=k>>b;
      if(divisor==3)odd*=inverse_odd(3);
      if(divisor==5)odd*=inverse_odd(5);
      return odd<<twos;
    }
  };
 public:
#endif
  unsigned counter_reg() const noexcept { return counter_; }
  unsigned counter_bytes() const noexcept { return counter_mask_==UINT64_MAX ? 8u : 4u; }
  bool has_compare() const noexcept { return count_==data_+3; }
  unsigned project(Regs& regs,unsigned budget,Clock::time_point deadline,Stats& total) const noexcept {
#if defined(__SIZEOF_INT128__)
    if(!count_ || (data_&1) || data_>2*max_pairs)return 0;
    const auto left=regs[counter_]&counter_mask_;
    const auto rounds=unsigned(std::min<Word>(left,budget/count_));
    if(rounds<8 || !Cone::get().valid)return 0;
    const unsigned n=rounds;
    const bool timed=deadline!=Clock::time_point::max();
    if(timed && Clock::now()>=deadline)return 0;

    // 32-bit writes zero the upper halves of both architectural registers.
    const Word mask=gates_[0].mask;
    const unsigned width=mask==UINT64_MAX ? 64 : 32;
    const Wide ring=width==64 ? ~Wide(0) : Wide(UINT64_MAX);
    const auto pack=[&](Word l,Word h) { return (Wide(h&mask)<<width)|(l&mask); };
    const unsigned pairs=data_/2;
    struct Pair { unsigned lo,hi; };
    struct Add { unsigned dst,src; bool subtract; Wide constant; };
    Pair dest[max_pairs];
    Add ops[max_pairs];
    unsigned vars=0,written=0;
    auto find=[&](unsigned lo,unsigned hi) {
      for(unsigned j=0;j<vars;++j)if(dest[j].lo==lo && dest[j].hi==hi)return j;
      return max_pairs;
    };
    for(unsigned i=0;i<pairs;++i) {
      const auto& l=gates_[2*i];
      const auto& h=gates_[2*i+1];
      if(l.mask!=mask || h.mask!=mask || l.dst==h.dst ||
          !((l.op==0 && h.op==2) || (l.op==5 && h.op==3)))return 0;
      unsigned j=find(l.dst,h.dst);
      if(j==max_pairs) {
        const unsigned bits=(1u<<l.dst)|(1u<<h.dst);
        if(written&bits)return 0;
        written|=bits;
        j=vars++;
        dest[j]={l.dst,h.dst};
      }
      ops[i]={j,max_pairs,l.op==5,0};
    }
    // A source must be an entire ordered pair, or two invariant words.
    // In particular the high word cannot read the just-written low word.
    for(unsigned i=0;i<pairs;++i) {
      const auto& l=gates_[2*i];
      const auto& h=gates_[2*i+1];
      if(written&((1u<<l.src)|(1u<<h.src))) {
        const unsigned j=find(l.src,h.src);
        if(j==max_pairs)return 0;
        ops[i].src=j;
      } else {
        ops[i].constant=pack(l.src==immediate?l.constant:regs[l.src],
                             h.src==immediate?h.constant:regs[h.src]);
      }
    }

    Wide answer[max_pairs],delta[max_pairs],change[max_pairs];
    for(unsigned j=0;j<vars;++j)
      answer[j]=delta[j]=pack(regs[dest[j].lo],regs[dest[j].hi]);
    Choose coef;
    unsigned degree=0;
    for(;;) {
      // F(x)=Ax+b. Compute d1=F(x)-x, then d(k+1)=(A-I)d(k).
      // change sees earlier writes in this round. Constants disappear after d1.
      std::fill_n(change,vars,Wide(0));
      for(unsigned i=0;i<pairs;++i) {
        const auto& op=ops[i];
        const Wide v=op.src==max_pairs ? (degree ? Wide(0) : op.constant)
                                      : delta[op.src]+change[op.src];
        change[op.dst]+=op.subtract ? -v : v;
      }
      Wide any=0;
      for(unsigned j=0;j<vars;++j)any|=(delta[j]=change[j]&ring);
      // The entire difference vector vanished. All subsequent terms are
      // identically zero for THIS input, even if A-I is not nilpotent.
      if(!any)break;
      if(degree==max_pairs)return 0;
      const Wide c=coef.next(n,++degree);
      for(unsigned j=0;j<vars;++j)answer[j]+=c*delta[j];
    }
    if(timed && Clock::now()>=deadline)return 0;
    for(unsigned j=0;j<vars;++j) {
      regs[dest[j].lo]=Word(answer[j])&mask;
      regs[dest[j].hi]=Word(answer[j]>>width)&mask;
    }
    regs[counter_]=left-n;
    ++total.salto_batches;
    total.salto_steps+=Word(n)*count_;
    total.salto_max_degree=std::max(total.salto_max_degree,Word(degree));
    return n;
#else
    (void)regs; (void)budget; (void)deadline; (void)total;
    return 0;
#endif
  }
