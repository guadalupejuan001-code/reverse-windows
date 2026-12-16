// Included in Cpu. Train only at the last scalar boundary, after the current
// operators and the translator have had their turn. No guest values cached.
 private:
  using SeriesClock = std::chrono::steady_clock;
#include "series_advisor.hpp"
  struct SeriesOp {
    enum Kind : std::uint8_t { Mulx, Adcx, Adox, Alu, Mov, Cmov, Vec, Bits, Shuffle,
                               Align, Swap, Sha, Store, StoreX,
                               Extend, Address, AluI, Compare, Test, Shift, Branch, Literal, LogicX, FloatX, CompareX, FromWord, ScalarMove, HalfMove } kind;
    std::int32_t disp;
    std::uint16_t opcode;
    std::uint8_t begin, end, dst, src, aux, width, prefix, rex, ext, imm;
    std::uint8_t base, index, scale;
    bool mem, aligned;
    bool extended() const noexcept { return kind>=LogicX; }
    bool floating() const noexcept { return kind==FloatX || kind==CompareX; }
    unsigned input_bytes() const noexcept {
      if(kind==Extend) return aux;
      if(kind==HalfMove) return 8;
      if(kind==FromWord) return (rex&8)?8:4;
      if(kind==CompareX) return prefix==0x66?8:4;
      if(kind==ScalarMove || (kind==FloatX && (prefix==0xf3 || prefix==0xf2)))
        return prefix==0xf3?4:8;
      return width;
    }
    retirement::Family family;
  };
  struct SeriesPlan {
    static constexpr unsigned capacity=32, bytes=224;
    std::uint64_t physical=0;
    unsigned count=0, size=0, inspected=0;
    std::array<std::uint8_t,bytes> wire;
    std::array<SeriesOp,capacity> ops;
    // Over GF(2), each output bit is an XOR of the same subset of input registers.
    std::array<std::uint16_t,16> expressions{};
    unsigned outputs=0, xor_count=0, extensions=0;
    bool folded=false, terminal_store=false;
  };
  struct SeriesHint {
    std::uint64_t address=0;
    std::uint16_t features=0;
    std::uint8_t wait=0, misses=0;
    bool delayed=false;
  };
  SeriesAdvisor advisor_{};
  bool advisor_enabled_=true;
  struct SeriesCache { std::array<SeriesPlan,128> plans; };
  std::array<SeriesHint,1024> series_hints_{};
  std::unique_ptr<SeriesCache> series_cache_;
  static unsigned series_index(std::uint64_t ip) noexcept {
    return unsigned(((ip^(ip>>12))*0x9e3779b185ebca87ULL)>>54);
  }
  void forget_series() noexcept { series_hints_={}; series_cache_.reset(); advisor_=SeriesAdvisor{}; }
  static bool integer_series_start(unsigned op) noexcept {
    return op==0x63 || op==0x8d || op==0x81 || op==0x83 || op==0x85 ||
           op==0xc1 || op==0xd1 || op==0xd3 || (op>=0xb8 && op<=0xbf) ||
           (op<0x40 && ((op&7)==1 || (op&7)==3));
  }
  void learn_series(std::uint64_t ip,unsigned op,unsigned b,unsigned c,unsigned d,unsigned family) noexcept {
    if (op==0xc4 && ((b&31)!=2 || d!=0xf6)) return;
    const bool explore=op==0x0f && !(b==0xb6 || b==0xb7 || b==0xbe || b==0xbf || b==0x38 || b==0x3a || b==0x10 || b==0x11 || b==0x28 || b==0x29 ||
        b==0x6f || b==0x7f || b==0x70 || b==0xe7 || b==0xfe || b==0xef || (b>=0x40 && b<=0x4f));
    // Any successful SIMD retirement may become a new start, even if this
    // version cannot yet represent its semantics. Decoding is authoritative.
    if(explore && family!=unsigned(retirement::Family::Simd)) return;
    auto& h=series_hints_[series_index(ip)];
    if(h.address!=ip) {
      h={ip};
      auto& s=dispatch_.stats.control.series;
      ++s.learned;
      if(explore) {
        ++s.eligible_sites;
        if(advisor_enabled_) h.features=std::uint16_t(SeriesAdvisor::features(b,c));
      }
    }
  }
  static void compose_series(SeriesPlan& p) noexcept;
  static void decode_series(SeriesPlan& plan,unsigned room) noexcept;
  unsigned apply_series(LaplaceDispatch::Path path,unsigned budget);
 public:
  // Test control: turn off only the selector, keeping all exact operators.
  void enable_series_advisor(bool enabled) noexcept {
    if(advisor_enabled_!=enabled) { forget_series(); advisor_enabled_=enabled; }
  }
  bool series_candidate() noexcept {
    auto& h=series_hints_[series_index(eip)];
    if (h.address!=eip || !eip) return false;
    if (h.wait) { --h.wait; return false; }
    if(!directing()) return false;
    if(h.features && !h.delayed) {
      auto& s=dispatch_.stats.control.series;
      ++s.predictions;
      if(advisor_.defer(h.features)) {
        // Defer three visits at most. Force the next eligible probe even
        // for a negative estimate. Warm plans never consult the network.
        ++s.deferred_once;
        h.delayed=true;
        h.wait=2;
        return false;
      }
    }
    return true;
  }
  unsigned try_laplace_series(LaplaceDispatch::Path path,unsigned grant,
        SeriesClock::time_point deadline=SeriesClock::time_point::max()) {
    if(grant<2 || !directing() || unsigned(path)>=LaplaceDispatch::Paths ||
       !eip || series_hints_[series_index(eip)].address!=eip || laplace_codec_stop(eip) ||
       (deadline!=SeriesClock::time_point::max() && SeriesClock::now()>=deadline))return 0;
    return govern<LaplaceGovernor::Series>(grant,[&]() -> unsigned {
      auto& h=series_hints_[series_index(eip)];
      auto n=apply_series(path,grant);
      if(h.features) {
        auto& s=dispatch_.stats.control.series;
        ++s.feedbacks;
        if(advisor_.feedback(h.features,n!=0)) ++s.trained;
        if(h.delayed && n) ++s.recovered_delays;
        h.features=0;
      }
      if(n) h.misses=h.wait=0;
      else {
        h.misses=std::uint8_t(std::min(9U,h.misses+1U));
        if(h.misses>=2)h.wait=(1U<<(h.misses-1))-1;
      }
      return n;
    });
  }
