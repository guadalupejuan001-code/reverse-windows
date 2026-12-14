// Included in Cpu. Train only at the last scalar boundary, after the current
// operators and the translator have had their turn. No guest values cached.
 private:
  using SeriesClock = std::chrono::steady_clock;
  struct SeriesOp {
    enum Kind : std::uint8_t { Mulx, Adcx, Adox, Alu, Mov, Cmov, Vec, Bits, Shuffle,
                               Align, Swap, Sha, Store, StoreX } kind;
    std::int32_t disp;
    std::uint16_t opcode;
    std::uint8_t begin, end, dst, src, aux, width, prefix, rex, ext, imm;
    std::uint8_t base, index, scale;
    bool mem, aligned;
    retirement::Family family;
  };
  struct SeriesPlan {
    static constexpr unsigned capacity=32, bytes=224;
    std::uint64_t physical=0;
    unsigned count=0, size=0, inspected=0;
    std::array<std::uint8_t,bytes> wire;
    std::array<SeriesOp,capacity> ops;
  };
  struct SeriesHint { std::uint64_t address=0; unsigned wait=0, misses=0; };
  struct SeriesCache { std::array<SeriesPlan,128> plans; };
  std::array<SeriesHint,1024> series_hints_{};
  std::unique_ptr<SeriesCache> series_cache_;
  static unsigned series_index(std::uint64_t ip) noexcept {
    return unsigned(((ip^(ip>>12))*0x9e3779b185ebca87ULL)>>54);
  }
  void forget_series() noexcept { series_hints_={}; series_cache_.reset(); }
  void learn_series(std::uint64_t ip,unsigned op,unsigned b,unsigned c,unsigned d) noexcept {
    if (op==0xc4 && ((b&31)!=2 || d!=0xf6)) return;
    if (op==0x0f && !(b==0x38 || b==0x3a || b==0x10 || b==0x11 || b==0x28 || b==0x29 ||
        b==0x6f || b==0x7f || b==0x70 || b==0xe7 || b==0xfe || b==0xef || (b>=0x40 && b<=0x4f))) return;
    auto& h=series_hints_[series_index(ip)];
    if(h.address!=ip) { h={ip,0,0}; ++dispatch_.stats.control.series.learned; }
    (void)c;
  }
  static void decode_series(SeriesPlan& plan,unsigned room) noexcept;
  unsigned apply_series(LaplaceDispatch::Path path,unsigned budget);
 public:
  bool series_candidate() noexcept {
    auto& h=series_hints_[series_index(eip)];
    if (h.address!=eip || !eip) return false;
    if (h.wait) { --h.wait; return false; }
    return directing();
  }
  unsigned try_laplace_series(LaplaceDispatch::Path path,unsigned grant,
        SeriesClock::time_point deadline=SeriesClock::time_point::max()) {
    if(grant<2 || !directing() || unsigned(path)>=LaplaceDispatch::Paths ||
       !eip || series_hints_[series_index(eip)].address!=eip || laplace_codec_stop(eip) ||
       (deadline!=SeriesClock::time_point::max() && SeriesClock::now()>=deadline))return 0;
    return govern<LaplaceGovernor::Series>(grant,[&]() -> unsigned {
      auto& h=series_hints_[series_index(eip)];
      auto n=apply_series(path,grant);
      if(n) h.misses=h.wait=0;
      else {
        h.misses=std::min(9U,h.misses+1);
        if(h.misses>=2)h.wait=(1U<<(h.misses-1))-1;
      }
      return n;
    });
  }
