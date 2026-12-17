// Laplace and the decoders of a real PC. See the declaration in x86_cpu.hpp.
// Everything here is ring 3, 64-bit, ordinary RAM, and runs on the control
// bus (a RAM lane hands the instruction over first). Nothing is guessed:
// a call is answered only after Laplace's own decoder has produced exactly
// the bytes the guest's function wrote, four times, with no other change
// visible through its arguments.

namespace laplace_codec_detail {
inline std::uint64_t hash64(const std::uint8_t* p, std::size_t n) noexcept {
  std::uint64_t h = 1469598103934665603ULL;
  for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
  return h;
}
constexpr std::uint64_t kMinCallSteps = 20000;      // a 32 KiB chunk costs far more
constexpr std::uint64_t kMaxBytes = 64ULL << 20;    // an ESD solid chunk (LZMS) is up to 64 MiB
constexpr std::uint64_t kMaxSmallChunk = 1ULL << 20; // WIM and CompactOS chunks (XPRESS, LZX)
constexpr unsigned kMaxAttempts = 96;                 // decodes tried for one sampled call
constexpr std::uint64_t kMaxTriedBytes = 256ULL << 20; // guest bytes read while trying one call
constexpr unsigned kMissesBeforeIgnore = 3;
constexpr unsigned kConfirmations = 4, kVerifyEvery = 64;
inline bool user_pointer(std::uint64_t v) noexcept { return v >= 0x10000 && v < (1ULL << 47); }
inline bool length(std::uint64_t v) noexcept { return v >= 1 && v <= kMaxBytes; }
}  // namespace laplace_codec_detail

inline void Cpu::laplace_codec_sample(std::uint64_t target, std::uint64_t return_ip, bool chunk) {
  using namespace laplace_codec_detail;
  const bool due = codec_countdown_ == 0;
  if (due) codec_countdown_ = codec_sample_every_;
  if (!is_long_mode()) return;
  // A gated target is answered or verified at its first instruction.
  for (unsigned g = 0; g < codec_gate_count_; ++g)
    if (codec_gates_[g].target == target && codec_gates_[g].cr3 == cr3) return;
  // A remembered target is watched on every call until it is decided.
  bool known = false;
  for (const auto& c : codec_candidates_) {
    if (c.target != target || c.cr3 != cr3) continue;
    if (c.unsafe) return;
    known = c.confirmations != 0;
  }
  if (!known && !due) {
    if (!chunk) return;
    // A poor prediction goes back to periodic sampling. Do not keep
    // interrupting the lane for a short helper or an unrelated API.
    for (const auto& m : codec_misses_)
      if (m.target == target && m.cr3 == cr3) return;
  }
  // CALL has already pushed the return address. Never unwind it or inspect
  // arbitrary guest pages on a lane. Stop at the callee's first instruction,
  // including across an ARM64 chain boundary. Only a selected CALL stops.
  auto& w = codec_watch_;
  w = {};
  w.target = target; w.ret = return_ip; w.rsp = regs[ESP]; w.cr3 = cr3; w.start = instructions;
  w.early = !known && !due;
  codec_lane_pending_ = on_ram_lane();
  if (codec_lane_pending_) { codec_armed_ = true; return; }
  codec_begin_watch();
}

inline void Cpu::codec_begin_watch() {
  using namespace laplace_codec_detail;
  auto& w = codec_watch_;
  ++codec_calls_;
  ++codec_stats_.sampled;
  w.args[0] = regs[ECX]; w.args[1] = regs[EDX]; w.args[2] = regs[R8]; w.args[3] = regs[R9];
  for (unsigned i = 0; i < 3; ++i) {
    std::uint8_t b[8];
    if (!codec_copy(regs[ESP] + 0x28 + 8 * i, 8, b, false)) { w.args[4 + i] = 0; continue; }
    std::uint64_t v; std::memcpy(&v, b, 8); w.args[4 + i] = v;
  }
  for (unsigned i = 0; i < 7; ++i)
    w.side_ok[i] = user_pointer(w.args[i]) && codec_copy(w.args[i], 64, w.side[i].data(), false);
  w.active = true;
  codec_armed_ = true;
}

inline bool Cpu::codec_copy(std::uint64_t linear, std::size_t n, std::uint8_t* out, bool write,
                            const std::uint8_t* in) {
  while (n) {
    const auto page = linear & ~0xfffULL;
    const auto physical = laplace_user_page(page, write, nullptr, codec_acting_);
    if (!physical) return false;
    const auto offset = linear & 0xfffULL;
    const auto chunk = std::min<std::size_t>(n, 0x1000 - offset);
    if (write) memory.write_block(*physical + offset, in, chunk);
    else memory.read_block(*physical + offset, out, chunk);
    linear += chunk; n -= chunk;
    if (write) in += chunk; else out += chunk;
  }
  return true;
}

inline bool Cpu::codec_pages_ok(std::uint64_t linear, std::size_t n, bool write) {
  for (auto page = linear & ~0xfffULL; page < linear + n; page += 0x1000)
    if (!laplace_user_page(page, write, nullptr, codec_acting_)) return false;
  return true;
}

inline void Cpu::codec_count_learning() noexcept {
  codec_learning_ = 0;
  for (const auto& c : codec_candidates_)
    if (c.target && c.confirmations && !c.unsafe) ++codec_learning_;
}

inline bool Cpu::codec_decode_into(unsigned format, const std::vector<std::uint8_t>& in, std::uint8_t* out, std::size_t n) {
  if (format == 1) return laplace_codecs::xpress_huffman_decode(in.data(), in.size(), out, n);
  if (format == 2) return laplace_codecs::lzx_wim_decode(in.data(), in.size(), out, n);
  if (format == 3) return laplace_codecs::lzms_decode(in.data(), in.size(), out, n);
  return false;
}

inline bool Cpu::codec_decode(unsigned format, const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>& out) {
  if (format == 1) return laplace_codecs::xpress_huffman_decode(in.data(), in.size(), out.data(), out.size());
  if (format == 2) return laplace_codecs::lzx_wim_decode(in.data(), in.size(), out.data(), out.size());
  if (format == 3) return laplace_codecs::lzms_decode(in.data(), in.size(), out.data(), out.size());
  return false;
}

inline void Cpu::codec_returned() {
  using namespace laplace_codec_detail;
  auto w = codec_watch_;
  codec_watch_.active = false;
  codec_armed_ = codec_gate_count_ != 0;
  const auto steps = instructions - w.start;
  if (w.verify) {
    // The guest's own code ran a gated call: Laplace must still agree.
    for (unsigned g = 0; g < codec_gate_count_; ++g) {
      auto& gate = codec_gates_[g];
      if (gate.target != w.target || gate.cr3 != w.cr3) continue;
      const auto& r = gate.rule;
      std::vector<std::uint8_t> in(w.args[r.in_len]), want(w.args[r.out_len]), got(w.args[r.out_len]);
      bool same = length(in.size()) && length(want.size()) &&
                  codec_copy(w.args[r.in], in.size(), in.data(), false) &&
                  codec_copy(w.args[r.out], want.size(), want.data(), false) &&
                  codec_decode(r.format, in, got) && got == want &&
                  regs[EAX] == (r.rax_rule ? want.size() : r.rax);
      if (same) { ++codec_stats_.verified; gate.steps = (gate.steps * 7 + steps) / 8; }
      else {
        dispatch_.governor.results.clear();
        ++codec_stats_.mismatches;
        codec_gates_[g] = codec_gates_[--codec_gate_count_];
        codec_gates_[codec_gate_count_] = {};
        ++codec_stats_.released;
      }
      break;
    }
    codec_armed_ = codec_gate_count_ != 0;
    return;
  }
  if (steps < kMinCallSteps) {
    if (w.early) codec_misses_[codec_miss_next_++ % codec_misses_.size()] = {w.target, w.cr3, 0};
    return;
  }
  ++codec_stats_.long_calls;
  std::array<unsigned, 7> pointers{}, lengths{};
  unsigned np = 0, nl = 0;
  for (unsigned i = 0; i < 7; ++i) {
    if (user_pointer(w.args[i])) pointers[np++] = i;
    if (length(w.args[i])) lengths[nl++] = i;
  }
  if (np < 2 || nl < 2) return;
  // A function that was tried three times without matching is left alone.
  CodecMiss* miss = nullptr;
  for (auto& m : codec_misses_)
    if (m.target == w.target && m.cr3 == w.cr3) miss = &m;
  if (miss && miss->count >= kMissesBeforeIgnore) return;
  ++codec_stats_.evaluated;
  unsigned attempts = 0;
  std::uint64_t tried = 0;
  // A previous byte-for-byte match predicts only the order of decoder
  // trials for the same target and argument layout. All four independent
  // confirmations and subsequent guest rechecks are still required.
  const CodecHypothesis* prior = nullptr;
  if (directing()) for (const auto& c : codec_candidates_)
    if (c.target == w.target && c.cr3 == w.cr3 && c.confirmations && !c.unsafe) prior = &c.rule;
  std::optional<CodecHypothesis> found;
  std::vector<std::uint8_t> in, want, got;
  std::uint64_t got_capacity = 0;
  for (unsigned a = 0; a < np && !found; ++a)
    for (unsigned b = 0; b < nl && !found; ++b) {
      const auto si = pointers[a], sl = lengths[b];
      if (si == sl || w.args[sl] < 16 || tried + w.args[sl] > kMaxTriedBytes) continue;
      in.resize(w.args[sl]);
      tried += in.size();
      if (!codec_copy(w.args[si], in.size(), in.data(), false)) continue;
      for (unsigned c = 0; c < np && !found; ++c)
        for (unsigned d = 0; d < nl && !found; ++d) {
          const auto so = pointers[c], sol = lengths[d];
          if (so == si || so == sl || sol == si || sol == sl || sol == so || w.args[sol] < 64 ||
              in.size() > w.args[sol] + 4096) continue;  // a compressed chunk is not much larger than its bytes
          bool read_want = false;
          const unsigned first = prior && prior->in == si && prior->in_len == sl &&
              prior->out == so && prior->out_len == sol ? prior->format : 1;
          for (unsigned i = 1; i <= 3 && !found; ++i) {
            const auto format = i == 1 ? first : i == first ? 1U : i;
            if (format < 3 && (in.size() > kMaxSmallChunk || w.args[sol] > kMaxSmallChunk)) continue;
            if (++attempts > kMaxAttempts) goto tried_enough;
            if (got_capacity < w.args[sol]) { got.resize(w.args[sol]); got_capacity = w.args[sol]; }
            if (directing()) {
              ++dispatch_.stats.control.codec_decodes;
              if (i == 1 && first != 1) ++dispatch_.stats.control.codec_priority;
            }
            if (!codec_decode_into(format, in, got.data(), w.args[sol])) continue;  // garbage fails here, cheaply
            if (!read_want) {
              want.resize(w.args[sol]);
              if (tried + want.size() > kMaxTriedBytes || !codec_copy(w.args[so], want.size(), want.data(), false))
                goto tried_enough;
              tried += want.size();
              read_want = true;
            }
            if (std::memcmp(got.data(), want.data(), want.size()) == 0) {
              CodecHypothesis h;
              h.format = std::uint8_t(format);
              h.in = std::uint8_t(si); h.in_len = std::uint8_t(sl);
              h.out = std::uint8_t(so); h.out_len = std::uint8_t(sol);
              h.rax_rule = regs[EAX] == want.size() ? 1 : 0;
              h.rax = h.rax_rule ? 0 : regs[EAX];
              found = h;
            }
          }
        }
    }
tried_enough:
  if (!found) {
    // A guest whose long calls are not decoders (Linux, most of Windows'
    // boot) is sampled less and less, down to one call in 4096; a target that
    // ever matches is watched on every call regardless, and a match brings the
    // sampling back to its base rate.
    if (codec_sample_every_ < 4096) codec_sample_every_ = std::min(codec_sample_every_ * 2, 4096U);
    if (!miss) {
      miss = &codec_misses_[codec_miss_next_++ % codec_misses_.size()];
      *miss = {w.target, w.cr3, 0};
    }
    ++miss->count;
    return;
  }
  if (miss) *miss = {};
  codec_sample_every_ = codec_sample_base_;
  ++codec_stats_.matched;
  auto rule = *found;
  // What else the call changed through its arguments. One output size is
  // reproduced; anything else means Laplace cannot answer for it.
  bool unsafe = false;
  for (unsigned i = 0; i < 7 && !unsafe; ++i) {
    if (i == rule.in || i == rule.out) continue;
    if (!w.side_ok[i]) {
      // The watcher only reads pages the guest has already accessed. A page it
      // could not read at the call but can read now was touched meanwhile:
      // nothing shows what changed there, so Laplace does not answer for it.
      if (user_pointer(w.args[i]) && codec_pages_ok(w.args[i], 64, false)) unsafe = true;
      continue;
    }
    std::array<std::uint8_t, 64> now{};
    if (!codec_copy(w.args[i], 64, now.data(), false)) { unsafe = true; break; }
    if (now == w.side[i]) continue;
    unsigned first = 64, last = 0;
    for (unsigned k = 0; k < 64; ++k)
      if (now[k] != w.side[i][k]) { first = std::min(first, k); last = k; }
    bool size_write = false;
    for (unsigned width : {4U, 8U}) {
      if (size_write || rule.size_slot != 0xff || last - first >= width) continue;
      for (unsigned off = last + 1 >= width ? last + 1 - width : 0; off <= first && off + width <= 64; ++off) {
        std::uint64_t v = 0;
        std::memcpy(&v, now.data() + off, width);
        if (v != w.args[rule.out_len]) continue;
        rule.size_slot = std::uint8_t(i); rule.size_offset = std::uint8_t(off); rule.size_width = std::uint8_t(width);
        size_write = true;
        break;
      }
    }
    if (!size_write) unsafe = true;
  }
  CodecEntry* entry = nullptr;
  for (auto& c : codec_candidates_)
    if (c.target == w.target && c.cr3 == w.cr3) entry = &c;
  if (!entry) {
    entry = &codec_candidates_[0];
    for (auto& c : codec_candidates_)
      if (!c.target || c.confirmations < entry->confirmations) entry = &c;
    *entry = {};
    entry->target = w.target; entry->cr3 = w.cr3;
  }
  if (unsafe) {
    if (!entry->unsafe) ++codec_stats_.unsafe;
    entry->unsafe = true;
    codec_count_learning();
    return;
  }
  if (entry->confirmations && entry->rule == rule) ++entry->confirmations;
  else { entry->rule = rule; entry->confirmations = 1; }
  codec_count_learning();
  entry->steps = entry->steps ? (entry->steps * 3 + steps) / 4 : steps;
  if (entry->confirmations < kConfirmations || codec_gate_count_ == codec_gates_.size()) return;
  std::array<std::uint8_t, 64> code{};
  if (!codec_copy(w.target, code.size(), code.data(), false)) return;
  entry->code_hash = hash64(code.data(), code.size());
  codec_gates_[codec_gate_count_++] = *entry;
  *entry = {};
  codec_count_learning();
  ++codec_stats_.gates;
  if (rule.format == 1) ++codec_stats_.xpress;
  else if (rule.format == 2) ++codec_stats_.lzx;
  else ++codec_stats_.lzms;
  codec_armed_ = true;
}

inline bool Cpu::laplace_codec_step() {
  using namespace laplace_codec_detail;
  if (!codec_enabled_ || !is_long_mode() || cpl() != 3) return false;
  if (codec_lane_pending_ && eip == codec_watch_.target) {
    lane_board();  // no changes until the bus retries this instruction
    codec_lane_pending_ = false;
    codec_armed_ = codec_gate_count_ != 0;
    // An intervening switch or a reused stack cannot supply this sample.
    const auto& w = codec_watch_;
    std::uint64_t ret = 0;
    if (cr3 == w.cr3 && regs[ESP] == w.rsp &&
        codec_copy(w.rsp, 8, reinterpret_cast<std::uint8_t*>(&ret), false) && ret == w.ret) {
      ++codec_stats_.lane_samples;
      codec_begin_watch();
    }
    return false;
  }
  if (codec_watch_.active && eip == codec_watch_.ret) {
    if (cr3 != codec_watch_.cr3 || regs[ESP] != codec_watch_.rsp + 8) return false;
    if (on_ram_lane()) lane_board();
    codec_returned();
    return false;  // the instruction at the return address runs as usual
  }
  CodecEntry* gate = nullptr;
  for (unsigned g = 0; g < codec_gate_count_; ++g)
    if (codec_gates_[g].target == eip && codec_gates_[g].cr3 == cr3) gate = &codec_gates_[g];
  if (!gate) return false;
  if (on_ram_lane()) lane_board();
  struct Acting {
    bool& flag;
    explicit Acting(bool& f) : flag(f) { flag = true; }
    ~Acting() { flag = false; }
  } acting(codec_acting_);
  std::array<std::uint8_t, 64> code{};
  if (!codec_copy(eip, code.size(), code.data(), false) || hash64(code.data(), code.size()) != gate->code_hash) {
    // Other code now lives at this address: Laplace lets go of it.
    dispatch_.governor.results.clear();
    *gate = codec_gates_[--codec_gate_count_];
    codec_gates_[codec_gate_count_] = {};
    ++codec_stats_.released;
    codec_armed_ = codec_gate_count_ || codec_watch_.active;
    return false;
  }
  std::array<std::uint64_t, 7> args{regs[ECX], regs[EDX], regs[R8], regs[R9], 0, 0, 0};
  for (unsigned i = 0; i < 3; ++i) {
    std::uint8_t b[8];
    if (!codec_copy(regs[ESP] + 0x28 + 8 * i, 8, b, false)) return false;
    std::memcpy(&args[4 + i], b, 8);
  }
  std::uint8_t rb[8];
  if (!codec_copy(regs[ESP], 8, rb, false)) return false;
  std::uint64_t ret;
  std::memcpy(&ret, rb, 8);
  const auto& r = gate->rule;
  const auto in_len = args[r.in_len], out_len = args[r.out_len];
  const auto in_ptr = args[r.in], out_ptr = args[r.out];
  const auto limit = r.format == 3 ? kMaxBytes : kMaxSmallChunk;
  if (!length(in_len) || !length(out_len) || in_len > limit || out_len > limit ||
      !user_pointer(in_ptr) || !user_pointer(out_ptr) ||
      (in_ptr < out_ptr + out_len && out_ptr < in_ptr + in_len)) { ++codec_stats_.declined; return false; }
  if (++gate->hits % kVerifyEvery == 0 && !codec_watch_.active) {
    // This call runs the guest's own code; its answer is compared at return.
    auto& w = codec_watch_;
    w = {};
    w.active = w.verify = true;
    w.target = eip; w.ret = ret; w.rsp = regs[ESP]; w.cr3 = cr3; w.start = instructions;
    w.args = args;
    return false;
  }
  std::vector<std::uint8_t> in(in_len), out;
  if (!codec_copy(in_ptr, in_len, in.data(), false)) { ++codec_stats_.declined; return false; }
  auto& memo = dispatch_.governor.results;
  const LaplaceResults::Key key{cr3, eip, r.format, std::size_t(out_len)};
  const auto reuse = directing() ? memo.lookup(key, in) : LaplaceResults::Probe{};
  if (!reuse.bytes) {
    out.resize(out_len);
    if (!codec_decode(r.format, in, out)) { ++codec_stats_.declined; return false; }
  }
  if (!codec_pages_ok(out_ptr, out_len, true)) { ++codec_stats_.declined; return false; }
  std::uint64_t size_at = 0;
  if (r.size_slot != 0xff) {
    size_at = args[r.size_slot] + r.size_offset;
    if (!user_pointer(args[r.size_slot]) || !codec_pages_ok(size_at, r.size_width, true)) {
      ++codec_stats_.declined; return false;
    }
  }
  // Every page is checked: from here on nothing refuses.
  codec_copy(out_ptr, out_len, nullptr, true, reuse.bytes ? reuse.bytes->data() : out.data());
  if (r.size_slot != 0xff) {
    std::uint8_t v[8];
    std::memcpy(v, &out_len, 8);
    codec_copy(size_at, r.size_width, nullptr, true, v);
  }
  regs[EAX] = r.rax_rule ? out_len : r.rax;
  regs[ESP] += 8;
  eip = ret; ip_written_ = true;
  ++instructions;
  if (reuse.bytes) {
    ++dispatch_.stats.control.reuse_hits;
    dispatch_.stats.control.reuse_bytes += out_len;
  } else if (reuse.admit) {
    dispatch_.stats.control.reuse_stores += memo.remember(key, std::move(in), std::move(out));
  }
  ++codec_stats_.takeovers;
  codec_stats_.takeover_bytes += out_len;
  codec_stats_.saved_steps += gate->steps;
  return true;
}
