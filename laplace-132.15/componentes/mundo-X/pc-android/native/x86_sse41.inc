  // SSE4.1, the 66-prefixed forms of the 0F 38 and 0F 3A maps (legacy SSE
  // encoding; VEX forms are not part of this CPU). Integer forms are exact.
  // ROUND* and DPP* use the guest MXCSR through HostRound and report status
  // with simd_status(), like the rest of the SSE arithmetic. The immediate of
  // a 0F 3A form is fetched before any memory operand is read, so a
  // RIP-relative operand is resolved after the whole instruction.
  static bool sse41_0f38_opcode(unsigned sub) noexcept {
    return sub == 0x10 || sub == 0x14 || sub == 0x15 || sub == 0x17 ||
           (sub >= 0x20 && sub <= 0x25) || (sub >= 0x28 && sub <= 0x2b) ||
           (sub >= 0x30 && sub <= 0x35) || (sub >= 0x38 && sub <= 0x41);
  }
  static bool sse41_0f3a_opcode(unsigned sub) noexcept {
    return (sub >= 0x08 && sub <= 0x0e) || (sub >= 0x14 && sub <= 0x17) ||
           (sub >= 0x20 && sub <= 0x22) || (sub >= 0x40 && sub <= 0x42);
  }

  bool try_sse41_0f38(unsigned sub) {
    if (!sse41_0f38_opcode(sub)) return false;
    if (!operand_override_ || repeat_)
      fail("SSE4.1 requires the 66 mandatory prefix", FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m = modrm();
    require_xmm(m.reg);
    if ((sub >= 0x20 && sub <= 0x25) || (sub >= 0x30 && sub <= 0x35)) {
      // PMOVSX/PMOVZX: the memory form reads only the bytes it widens.
      static constexpr unsigned from[] = {1, 1, 1, 2, 2, 4}, to[] = {2, 4, 8, 4, 8, 8};
      const unsigned k = sub & 15U, f = from[k], t = to[k], count = 16 / t;
      std::array<std::uint8_t, 16> source{};
      if (m.rm.is_register) { require_xmm(m.rm.index); source = xmm[m.rm.index]; }
      else packed_set(source, 0, f * count, get(m.rm, f * count));
      std::array<std::uint8_t, 16> result{};
      for (unsigned i = 0; i < count; ++i) {
        auto value = packed_lane(source, i * f, f);
        if (sub < 0x30) value = std::uint64_t(signed_value(value, f));
        packed_set(result, i * t, t, value);
      }
      xmm[m.reg] = result;
      return true;
    }
    if (sub == 0x2a) { // MOVNTDQA xmm, m128
      require_memory(m.rm);
      xmm[m.reg] = read_xmm_operand(m.rm, true);
      return true;
    }
    const auto source = read_xmm_operand(m.rm, true);
    const auto mask = xmm[0];
    auto result = xmm[m.reg];
    const auto lanes = [&](unsigned bytes, auto&& op) {
      for (unsigned at = 0; at < 16; at += bytes)
        packed_set(result, at, bytes, op(packed_lane(result, at, bytes), packed_lane(source, at, bytes)));
    };
    const auto smin = [](unsigned bytes) {
      return [bytes](std::uint64_t a, std::uint64_t b) {
        return signed_value(a, bytes) <= signed_value(b, bytes) ? a : b;
      };
    };
    const auto smax = [](unsigned bytes) {
      return [bytes](std::uint64_t a, std::uint64_t b) {
        return signed_value(a, bytes) >= signed_value(b, bytes) ? a : b;
      };
    };
    switch (sub) {
      case 0x10: // PBLENDVB: XMM0 byte sign bits select the source.
        for (unsigned i = 0; i < 16; ++i) if (mask[i] & 0x80U) result[i] = source[i];
        break;
      case 0x14: case 0x15: { // BLENDVPS / BLENDVPD
        const unsigned bytes = sub == 0x14 ? 4 : 8;
        for (unsigned at = 0; at < 16; at += bytes)
          if (mask[at + bytes - 1] & 0x80U) packed_set(result, at, bytes, packed_lane(source, at, bytes));
        break;
      }
      case 0x17: { // PTEST: ZF from AND, CF from ANDN; AF, OF, PF and SF clear.
        bool zero = true, carry = true;
        for (unsigned i = 0; i < 16; ++i) {
          if (result[i] & source[i]) zero = false;
          if (std::uint8_t(~result[i]) & source[i]) carry = false;
        }
        set_flag(ZF, zero); set_flag(CF, carry);
        set_flag(AF, false); set_flag(OF, false); set_flag(PF, false); set_flag(SF, false);
        return true;
      }
      case 0x28: // PMULDQ: signed low dwords of each qword.
        lanes(8, [](std::uint64_t a, std::uint64_t b) {
          return std::uint64_t(std::int64_t(std::int32_t(a)) * std::int64_t(std::int32_t(b)));
        });
        break;
      case 0x29: // PCMPEQQ
        lanes(8, [](std::uint64_t a, std::uint64_t b) { return a == b ? ~std::uint64_t{0} : 0; });
        break;
      case 0x2b: { // PACKUSDW: destination dwords, then source dwords.
        const auto destination = result;
        for (unsigned i = 0; i < 8; ++i) {
          const auto& from = i < 4 ? destination : source;
          const auto value = signed_value(packed_lane(from, (i & 3U) * 4, 4), 4);
          packed_set(result, i * 2, 2, std::uint64_t(std::clamp<std::int64_t>(value, 0, 0xffff)));
        }
        break;
      }
      case 0x38: lanes(1, smin(1)); break; // PMINSB
      case 0x39: lanes(4, smin(4)); break; // PMINSD
      case 0x3a: lanes(2, [](std::uint64_t a, std::uint64_t b) { return std::min(a, b); }); break; // PMINUW
      case 0x3b: lanes(4, [](std::uint64_t a, std::uint64_t b) { return std::min(a, b); }); break; // PMINUD
      case 0x3c: lanes(1, smax(1)); break; // PMAXSB
      case 0x3d: lanes(4, smax(4)); break; // PMAXSD
      case 0x3e: lanes(2, [](std::uint64_t a, std::uint64_t b) { return std::max(a, b); }); break; // PMAXUW
      case 0x3f: lanes(4, [](std::uint64_t a, std::uint64_t b) { return std::max(a, b); }); break; // PMAXUD
      case 0x40: // PMULLD: low 32 bits of each product.
        lanes(4, [](std::uint64_t a, std::uint64_t b) { return std::uint64_t(std::uint32_t(a * b)); });
        break;
      case 0x41: { // PHMINPOSUW: lowest word and its index; the rest is zero.
        unsigned best = 0;
        for (unsigned i = 1; i < 8; ++i)
          if (packed_lane(source, i * 2, 2) < packed_lane(source, best * 2, 2)) best = i;
        result = {};
        packed_set(result, 0, 2, packed_lane(source, best * 2, 2));
        packed_set(result, 2, 2, best);
        break;
      }
    }
    xmm[m.reg] = result;
    return true;
  }

  template <typename Float, typename Bits>
  Bits sse41_round(Bits raw, unsigned control, std::uint32_t& status) {
    constexpr bool single = sizeof(Float) == 4;
    constexpr Bits sign = Bits{1} << (single ? 31 : 63);
    constexpr Bits exponent = static_cast<Bits>(single ? 0x7f800000ULL : 0x7ff0000000000000ULL);
    constexpr Bits quiet = static_cast<Bits>(single ? 0x00400000ULL : 0x0008000000000000ULL);
    if ((raw & exponent) == exponent && (raw & ~(sign | exponent))) {
      if (!(raw & quiet)) status |= 1U; // SNaN signals invalid and is quieted.
      return raw | quiet;
    }
    if ((mxcsr & 0x40U) && !(raw & exponent)) raw &= sign; // DAZ
    const unsigned mode = (control & 4U) ? (mxcsr >> 13) & 3U : control & 3U;
    Float value{};
    std::memcpy(&value, &raw, sizeof(value));
    Float rounded{};
    {
      HostRound rounding((mxcsr & ~0x6000U) | (mode << 13));
      volatile Float input = value;
      volatile Float output = std::nearbyint(Float(input));
      rounded = output;
    }
    if (!(control & 8U) && rounded != value) status |= 32U; // Precision unless suppressed.
    Bits bits{};
    std::memcpy(&bits, &rounded, sizeof(bits));
    return bits;
  }

  // DPPS/DPPD: selected products, summed pairwise (DPPS) and broadcast to the
  // lanes of the low mask. Every step is an x86 binary operation of its own:
  // NaN operands propagate (the first one wins, quieted; SNaN raises IE), DAZ
  // and the denormal-operand check apply to its inputs, and FTZ to its rounded
  // result. Unselected products are +0.0 and raise nothing.
  template <typename Float, typename Bits>
  void sse41_dot(std::array<std::uint8_t, 16>& result, const std::array<std::uint8_t, 16>& source, unsigned imm) {
    constexpr unsigned n = sizeof(Float), lanes = 16 / n;
    constexpr Bits sign = Bits{1} << (8 * n - 1);
    constexpr Bits exponent = static_cast<Bits>(n == 4 ? 0x7f800000ULL : 0x7ff0000000000000ULL);
    constexpr Bits quiet = static_cast<Bits>(n == 4 ? 0x00400000ULL : 0x0008000000000000ULL);
    const bool daz = (mxcsr & 0x40U) != 0, ftz = (mxcsr & 0x8000U) != 0;
    std::uint32_t status = 0;
    const auto is_nan = [&](Bits x) { return (x & exponent) == exponent && (x & ~(sign | exponent)); };
    const auto input = [&](Bits x) {
      if (!(x & exponent) && (x & ~sign)) {
        if (daz) return Bits(x & sign);
        status |= 2U; // Denormal operand.
      }
      return x;
    };
    const auto step = [&](Bits a, Bits b, bool multiply) -> Bits {
      if (is_nan(a) || is_nan(b)) {
        if ((is_nan(a) && !(a & quiet)) || (is_nan(b) && !(b & quiet))) status |= 1U;
        return (is_nan(a) ? a : b) | quiet;
      }
      a = input(a);
      b = input(b);
      Float x, y;
      std::memcpy(&x, &a, n);
      std::memcpy(&y, &b, n);
      Float value;
      {
        HostRound rounding(mxcsr);
        volatile Float r = multiply ? x * y : x + y;
        value = r;
        status |= rounding.status();
      }
      Bits out;
      std::memcpy(&out, &value, n);
      if (ftz && !(out & exponent) && (out & ~sign)) {
        out &= sign;
        status |= 0x30U; // Underflow and precision.
      }
      return out;
    };
    Bits p[4] = {};
    for (unsigned i = 0; i < lanes; ++i)
      if (imm & (0x10U << i))
        p[i] = step(Bits(packed_lane(result, i * n, n)), Bits(packed_lane(source, i * n, n)), true);
    // Each result lane sums in its own order: lane i adds its pair starting
    // from the neighbouring product, then the other pair. Only NaN propagation
    // tells the orders apart (the first NaN operand wins). The sums run even
    // for lanes the low mask zeroes, so their exceptions are still raised.
    for (unsigned i = 0; i < lanes; ++i) {
      Bits total;
      if (lanes == 4)
        total = step(step(p[i ^ 1U], p[i], false), step(p[i ^ 3U], p[i ^ 2U], false), false);
      else
        total = step(p[i ^ 1U], p[i], false);
      packed_set(result, i * n, n, (imm & (1U << i)) ? total : 0);
    }
    simd_status(status);
  }

  bool try_sse41_0f3a(unsigned sub) {
    if (!sse41_0f3a_opcode(sub)) return false;
    if (!operand_override_ || repeat_)
      fail("SSE4.1 requires the 66 mandatory prefix", FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m = modrm();
    const unsigned imm = fetch8();
    const bool wide = (rex_ & 8U) != 0;
    switch (sub) {
      case 0x14: case 0x15: case 0x16: case 0x17: { // PEXTRB/W, PEXTRD/Q, EXTRACTPS
        require_xmm(m.reg);
        const unsigned bytes = sub == 0x14 ? 1 : sub == 0x15 ? 2 : (sub == 0x16 && wide) ? 8 : 4;
        const auto value = packed_lane(xmm[m.reg], (imm & (16 / bytes - 1)) * bytes, bytes);
        // A register destination is written as a whole, zero-extended GPR.
        if (m.rm.is_register) put(m.rm, bytes == 8 ? 8 : 4, value);
        else put(m.rm, bytes, value);
        return true;
      }
      case 0x20: case 0x22: { // PINSRB, PINSRD/Q
        require_xmm(m.reg);
        const unsigned bytes = sub == 0x20 ? 1 : wide ? 8 : 4;
        // PINSRB takes r32/m8: a register source is EDI, ESI... and its low byte,
        // never the AH-BH byte registers an 8-bit ModRM would name without REX.
        const auto value = m.rm.is_register && bytes == 1 ? get(m.rm, 4) & 0xffU : get(m.rm, bytes);
        packed_set(xmm[m.reg], (imm & (16 / bytes - 1)) * bytes, bytes, value);
        return true;
      }
      case 0x21: { // INSERTPS
        require_xmm(m.reg);
        std::uint64_t value;
        if (m.rm.is_register) {
          require_xmm(m.rm.index);
          value = packed_lane(xmm[m.rm.index], ((imm >> 6) & 3U) * 4, 4);
        } else value = get(m.rm, 4);
        auto& destination = xmm[m.reg];
        packed_set(destination, ((imm >> 4) & 3U) * 4, 4, value);
        for (unsigned lane = 0; lane < 4; ++lane)
          if (imm & (1U << lane)) packed_set(destination, lane * 4, 4, 0);
        return true;
      }
      case 0x0a: case 0x0b: { // ROUNDSS / ROUNDSD keep the upper destination lanes.
        require_xmm(m.reg);
        const unsigned bytes = sub == 0x0a ? 4 : 8;
        std::uint64_t raw;
        if (m.rm.is_register) { require_xmm(m.rm.index); raw = packed_lane(xmm[m.rm.index], 0, bytes); }
        else raw = get(m.rm, bytes);
        std::uint32_t status = 0;
        const auto value = bytes == 4 ? std::uint64_t(sse41_round<float, std::uint32_t>(std::uint32_t(raw), imm, status))
                                      : sse41_round<double, std::uint64_t>(raw, imm, status);
        simd_status(status);
        packed_set(xmm[m.reg], 0, bytes, value);
        return true;
      }
      default: break;
    }
    require_xmm(m.reg);
    const auto source = read_xmm_operand(m.rm, true);
    auto result = xmm[m.reg];
    switch (sub) {
      case 0x08: case 0x09: { // ROUNDPS / ROUNDPD
        const unsigned bytes = sub == 0x08 ? 4 : 8;
        std::uint32_t status = 0;
        for (unsigned at = 0; at < 16; at += bytes) {
          const auto raw = packed_lane(source, at, bytes);
          packed_set(result, at, bytes, bytes == 4
              ? std::uint64_t(sse41_round<float, std::uint32_t>(std::uint32_t(raw), imm, status))
              : sse41_round<double, std::uint64_t>(raw, imm, status));
        }
        simd_status(status);
        break;
      }
      case 0x0c: case 0x0d: case 0x0e: { // BLENDPS / BLENDPD / PBLENDW
        const unsigned bytes = sub == 0x0c ? 4 : sub == 0x0d ? 8 : 2;
        for (unsigned lane = 0; lane < 16 / bytes; ++lane)
          if (imm & (1U << lane)) packed_set(result, lane * bytes, bytes, packed_lane(source, lane * bytes, bytes));
        break;
      }
      case 0x40: sse41_dot<float, std::uint32_t>(result, source, imm); break;  // DPPS
      case 0x41: sse41_dot<double, std::uint64_t>(result, source, imm); break; // DPPD
      case 0x42: { // MPSADBW: eight sums of absolute differences of four bytes.
        const auto destination = result;
        const unsigned from = ((imm >> 2) & 1U) * 4, block = (imm & 3U) * 4;
        for (unsigned i = 0; i < 8; ++i) {
          unsigned total = 0;
          for (unsigned j = 0; j < 4; ++j) {
            const int a = destination[from + i + j], b = source[block + j];
            total += unsigned(a > b ? a - b : b - a);
          }
          packed_set(result, i * 2, 2, total);
        }
        break;
      }
    }
    xmm[m.reg] = result;
    return true;
  }
