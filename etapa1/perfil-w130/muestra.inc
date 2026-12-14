  struct Sample130 {
    inline static std::mutex lock;
    inline static std::unordered_map<std::string, unsigned> bins;
    unsigned left=1, seed=7313, n=0;
    std::uint64_t last=0;
    std::array<unsigned,10> code{}, gap{};
    void note(unsigned op, unsigned b, unsigned c, unsigned d, unsigned len,
              bool wide, bool p66, unsigned rep, unsigned priv, std::uint64_t step) noexcept {
      if (--left) return;
      if (!n) {seed=seed*1664525U+1013904223U;}
      const unsigned mode=op==15 ? (b==56||b==58?d:c):op==196?d:b;
      const unsigned name=op==15 ? (b==56||b==58?(b<<8)|c:0xf00|b):op==196 ? (0xc400|d):op;
      code[n]=name|(unsigned(wide)<<16)|(p66<<17)|((rep&3)<<18)|((priv&3)<<20)|(len<<22);
      if (op==15 || op==196 || op==0x8b || op==0x89 || op==0xff)
        code[n]|=((op==196?len==5?3:1:mode>>6)&3)<<26;
      gap[n]=unsigned(std::min<std::uint64_t>(step-last-1,99));last=step;
      if (++n!=10) {left=1;return;}
      n=0;left=1201+(seed>>21);
      try {
        std::ostringstream out;
        for (unsigned i=0;i<10;++i) {
          if(i)out<<" "<<std::dec<<gap[i]<<"/";
          out<<std::hex<<code[i];
        }
        std::lock_guard<std::mutex> guard(lock);
        const auto text=out.str();
        if (bins.size()<90000 || bins.count(text)) ++bins[text];
      } catch(...) {}
    }
    static std::string flush() {
      std::lock_guard<std::mutex> guard(lock);
      std::vector<std::pair<unsigned,std::string>> v;
      for(auto& a:bins)if(a.second>1)v.emplace_back(a.second,a.first);
      bins.clear();
      std::sort(v.rbegin(),v.rend());
      std::ostringstream out;
      for(unsigned i=0;i<std::min<std::size_t>(512,v.size());++i)
        out<<v[i].first<<" "<<v[i].second<<"\n";
      return out.str();
    }
  } sample130_;
