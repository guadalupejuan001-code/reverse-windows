// A per-vCPU online network predicts if a cold probe can issue >=2 instructions.
// No floating point, guest values, addresses, exceptions or memory in its input.
// Hard tanh, 10 bipolar inputs plus bias, 8 hidden units, signed margin.
// Quantized sign-gradient of hinge loss. Only the first actual attempt at
// a newly installed hint updates weights. The model never emits a result.
struct SeriesAdvisor {
  static constexpr unsigned inputs=11, hidden=8;
  using Weights=std::array<std::int8_t,inputs>;
  std::array<Weights,hidden> w{};
  std::array<std::int8_t,hidden> out{};
  // Exact memoization of a prediction until a gradient changes the weights.
  struct Memo {
    std::uint32_t generation=0;
    std::uint16_t feature=0;
    std::int16_t margin=0;
    std::uint8_t rejected=0;
  };
  std::array<Memo,64> cache{};
  std::uint32_t generation=1;
  unsigned observed=0;
  Memo& lookup(unsigned mask) noexcept {
    auto& m=cache[(mask^(mask>>5))&63];
    if(m.generation!=generation || m.feature!=mask)
      m={generation,std::uint16_t(mask),std::int16_t(score(mask)),0};
    return m;
  }
  SeriesAdvisor() noexcept {
    std::uint32_t seed=0x5e71131U;
    for(auto& row:w) for(auto& e:row) {
      seed=seed*1664525U+1013904223U;
      e=std::int8_t(int((seed>>16)%5)-2);
    }
  }
  // opcode byte and shape of ModRM. Never store immediate data or addresses.
  static unsigned features(unsigned byte,unsigned modrm) noexcept {
    return (byte&255) | ((modrm>=192 && modrm<256)?256:0)
      | (((modrm&7)==((modrm>>3)&7))?512:0) | 1024;
  }
  static int x(unsigned mask,unsigned k) noexcept {return ((mask>>k)&1)?1:-1;}
  static std::int8_t bounded(int n) noexcept {return std::int8_t(std::max(-16,std::min(n,16)));}
  int score(unsigned mask,Weights* saved=nullptr) const noexcept {
    int sum=0;
    for(unsigned j=0;j<hidden;++j) {
      int t=0;
      for(unsigned k=0;k<inputs;++k) t+=int(w[j][k])*x(mask,k);
      const auto a=std::min(16,std::max(-16,t));
      if(saved) (*saved)[j]=std::int8_t(a);
      sum+=int(out[j])*a;
    }
    return sum;
  }
  bool defer(unsigned mask) noexcept {
    if(observed<8) return false;
    auto& m=lookup(mask);
    // Recheck short-lived sites too, even when none recurs four times.
    return m.margin < -16 && (++m.rejected&7)!=0;
  }
  bool feedback(unsigned mask,bool issued) noexcept {
    Weights a{};
    const int y=issued?1:-1;
    if(observed<8) ++observed;
    if(y*lookup(mask).margin>=32) return false;
    score(mask,&a);
    if(!++generation) {cache={};generation=1;}
    for(unsigned j=0;j<hidden;++j) if(a[j]) {
      const int prev=out[j];
      out[j]=bounded(prev+(a[j]>0?y:-y));
      if(prev && a[j]<16 && a[j]>-16) {
        const int d=y*(prev>0?1:-1);
        for(unsigned k=0;k<inputs;++k) w[j][k]=bounded(w[j][k]+d*x(mask,k));
      }
    }
    return true;
  }
};
