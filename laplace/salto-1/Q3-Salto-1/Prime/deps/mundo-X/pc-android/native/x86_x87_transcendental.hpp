#pragma once

// x87 transcendental instructions: FSIN, FCOS, FSINCOS, FPTAN, FPATAN, F2XM1,
// FYL2X and FYL2XP1. Values are computed with 128-bit significands (about 120
// correct bits) and rounded once to the 64-bit extended significand under the
// current rounding control. These instructions ignore the precision-control
// field, as on the physical FPU. The trigonometric reduction uses the FPU's
// own 66-bit approximation of pi (C90FDAA2 2168C234 C), so a large argument
// gives the value an Intel processor gives, not the exact mathematical one.

#include "x86_ext80.hpp"
#include "x86_wide_integer.hpp"

#include <cstdint>

namespace cosmic_pc::x87_numeric {
namespace transcendental {

// (m / 2^127) * 2^e with m normalized (bit 127 set) unless the value is zero.
struct Big {
  bool neg = false;
  int e = 0;
  std::uint64_t hi = 0, lo = 0;
  bool zero() const { return !(hi | lo); }
};

inline Big normalized(bool neg, int e, std::uint64_t hi, std::uint64_t lo) {
  if (!(hi | lo)) return {neg, 0, 0, 0};
  if (!hi) { hi = lo; lo = 0; e -= 64; }
  while (!(hi >> 63)) {
    hi = (hi << 1) | (lo >> 63);
    lo <<= 1;
    --e;
  }
  return {neg, e, hi, lo};
}

inline Big negate(Big a) { a.neg = !a.neg; return a; }
inline Big absolute(Big a) { a.neg = false; return a; }

inline bool magnitude_less(const Big& a, const Big& b) {
  if (a.zero()) return !b.zero();
  if (b.zero()) return false;
  if (a.e != b.e) return a.e < b.e;
  return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo);
}

inline Big multiply(const Big& a, const Big& b) {
  if (a.zero() || b.zero()) return {a.neg != b.neg, 0, 0, 0};
  using wide_integer::multiply;
  const auto ll = multiply(a.lo, b.lo), lh = multiply(a.lo, b.hi);
  const auto hl = multiply(a.hi, b.lo), hh = multiply(a.hi, b.hi);
  std::uint64_t r[4]{ll.low, ll.high, hh.low, hh.high};
  const auto add_at = [&r](unsigned index, std::uint64_t value) {
    for (unsigned i = index; i < 4 && value; ++i) {
      r[i] += value;
      value = r[i] < value ? 1 : 0;
    }
  };
  add_at(1, lh.low); add_at(2, lh.high);
  add_at(1, hl.low); add_at(2, hl.high);
  const int e = a.e + b.e;
  if (r[3] >> 63) return {a.neg != b.neg, e + 1, r[3], r[2]};
  return {a.neg != b.neg, e, (r[3] << 1) | (r[2] >> 63), (r[2] << 1) | (r[1] >> 63)};
}

inline Big add(Big a, Big b) {
  if (a.zero()) return b;
  if (b.zero()) return a;
  if (magnitude_less(a, b)) std::swap(a, b);
  const int d = a.e - b.e;
  if (d >= 130) return a;
  std::uint64_t bh = b.hi, bl = b.lo;
  if (d >= 64) { bl = d == 64 ? bh : bh >> (d - 64); bh = 0; }
  else if (d > 0) { bl = (bl >> d) | (bh << (64 - d)); bh >>= d; }
  if (a.neg == b.neg) {
    const std::uint64_t lo = a.lo + bl;
    const bool c0 = lo < a.lo;
    const std::uint64_t h1 = a.hi + bh;
    const bool c1 = h1 < a.hi;
    const std::uint64_t hi = h1 + std::uint64_t(c0);
    const bool carry = c1 || hi < h1;
    if (carry) return {a.neg, a.e + 1, (hi >> 1) | (std::uint64_t{1} << 63), (lo >> 1) | (hi << 63)};
    return {a.neg, a.e, hi, lo};
  }
  const std::uint64_t lo = a.lo - bl;
  const std::uint64_t hi = a.hi - bh - (a.lo < bl);
  return normalized(a.neg, a.e, hi, lo);
}

inline Big subtract(const Big& a, const Big& b) { return add(a, negate(b)); }

inline Big divide(const Big& a, const Big& b) {
  if (a.zero()) return {a.neg != b.neg, 0, 0, 0};
  // Restoring division on a 129-bit remainder: 128 quotient bits.
  std::uint64_t rh = a.hi, rl = a.lo;
  bool top = false;  // bit 128 of the remainder
  int e = a.e - b.e;
  if (rh < b.hi || (rh == b.hi && rl < b.lo)) {
    top = (rh >> 63) != 0;
    rh = (rh << 1) | (rl >> 63);
    rl <<= 1;
    --e;
  }
  std::uint64_t qh = 0, ql = 0;
  for (unsigned i = 0; i < 128; ++i) {
    const bool ge = top || rh > b.hi || (rh == b.hi && rl >= b.lo);
    qh = (qh << 1) | (ql >> 63);
    ql = (ql << 1) | std::uint64_t(ge);
    if (ge) {
      const auto borrow = std::uint64_t(rl < b.lo);
      rl -= b.lo;
      rh -= b.hi + borrow;
    }
    top = (rh >> 63) != 0;
    rh = (rh << 1) | (rl >> 63);
    rl <<= 1;
  }
  return {a.neg != b.neg, e, qh, ql};
}

inline Big integer(std::uint64_t value, bool neg = false) { return normalized(neg, 127, 0, value); }
inline Big constant(std::uint64_t hi, std::uint64_t lo, int e) { return {false, e, hi, lo}; }

inline Big pi() { return constant(0xc90fdaa22168c234ULL, 0xc4c6628b80dc1cd1ULL, 1); }
inline Big half_pi() { return constant(0xc90fdaa22168c234ULL, 0xc4c6628b80dc1cd1ULL, 0); }
inline Big quarter_pi() { return constant(0xc90fdaa22168c234ULL, 0xc4c6628b80dc1cd1ULL, -1); }
inline Big three_quarter_pi() { return constant(0x96cbe3f9990e91a7ULL, 0x9394c9e8a0a5159cULL, 1); }
inline Big sixth_pi() { return constant(0x860a91c16b9b2c23ULL, 0x2dd99707ab3d688bULL, -1); }
inline Big ln2() { return constant(0xb17217f7d1cf79abULL, 0xc9e3b39803f2f6afULL, -1); }
inline Big inverse_ln2() { return constant(0xb8aa3b295c17f0bbULL, 0xbe87fed0691d3e88ULL, 0); }
inline Big sqrt3() { return constant(0xddb3d742c265539dULL, 0x92ba16b83c5c1dc4ULL, 0); }
inline Big one() { return constant(std::uint64_t{1} << 63, 0, 0); }

inline Big from(const detail::Operand& v) { return {v.negative, v.exponent, v.significand, 0}; }

// Stop a series when a term no longer reaches the 128-bit sum.
inline bool negligible(const Big& term, const Big& sum) { return term.zero() || term.e < sum.e - 132; }

// sin(r) and cos(r) for |r| <= pi/4 (a little more is fine).
inline void sine_cosine(const Big& r, Big& sine, Big& cosine) {
  const auto r2 = multiply(r, r);
  Big term = r;
  sine = r;
  for (std::uint64_t n = 1; n < 40; ++n) {
    term = negate(divide(multiply(term, r2), integer((2 * n) * (2 * n + 1))));
    if (negligible(term, sine)) break;
    sine = add(sine, term);
  }
  term = one();
  cosine = one();
  for (std::uint64_t n = 1; n < 40; ++n) {
    term = negate(divide(multiply(term, r2), integer((2 * n - 1) * (2 * n))));
    if (negligible(term, cosine)) break;
    cosine = add(cosine, term);
  }
}

// x - k*(pi66/2) exactly, and k mod 4, for a finite |x| < 2^63.
struct Reduced { Big r; unsigned quadrant = 0; };
inline Reduced reduce(const detail::Operand& x) {
  Reduced out;
  if (x.exponent < -1) { out.r = from(x); return out; }  // |x| < 0.5: no reduction
  // Units of 2^-67: X = sig << (exponent + 4); C = pi66/2 = ((pi64 << 2) | 3) << 2.
  constexpr std::uint64_t pi64 = 0xc90fdaa22168c234ULL;
  const unsigned shift = unsigned(x.exponent + 4);  // 3..66
  std::uint64_t X[3]{};
  if (shift < 64) {
    X[0] = x.significand << shift;
    X[1] = x.significand >> (64 - shift);
  } else {
    X[1] = x.significand << (shift - 64);
    X[2] = shift == 64 ? 0 : x.significand >> (128 - shift);
  }
  const std::uint64_t C0 = (pi64 << 4) | 0xc, C1 = pi64 >> 60;  // 68-bit constant
  // k = round(|x| * 2/pi). A neighbour of the exact quotient only changes the
  // quadrant used; the remainder stays within the range of the series.
  const auto ratio = multiply(absolute(from(x)), divide(one(), half_pi()));
  std::uint64_t k = 0;
  const auto half = add(ratio, constant(std::uint64_t{1} << 63, 0, -1));  // ratio + 1/2
  if (half.e >= 0) k = half.e >= 63 ? half.hi : half.hi >> (63 - half.e);
  // P = k * C (up to 132 bits)
  const auto p0 = wide_integer::multiply(k, C0), p1 = wide_integer::multiply(k, C1);
  std::uint64_t P[3]{p0.low, p0.high + p1.low, p1.high + (p0.high + p1.low < p0.high)};
  // D = X - P (signed)
  std::uint64_t D[3];
  std::uint64_t borrow = 0;
  for (unsigned i = 0; i < 3; ++i) {
    const auto d = X[i] - P[i];
    const auto b1 = std::uint64_t(X[i] < P[i]);
    D[i] = d - borrow;
    const auto b2 = std::uint64_t(d < borrow);
    borrow = b1 | b2;
  }
  bool negative = (D[2] >> 63) != 0;
  if (negative) {
    std::uint64_t carry = 1;
    for (auto& w : D) { w = ~w + carry; carry = carry && !w; }
  }
  // |D| < 2^69: fits in D[1]:D[0] plus a few bits of D[2], which is zero here.
  auto r = normalized(false, 127 - 67, D[1], D[0]);
  if (D[2]) r = normalized(false, 127 - 67 + 64, D[2], D[1]);
  r.neg = negative != x.negative;
  out.r = r;
  out.quadrant = unsigned(k & 3U);
  if (x.negative) out.quadrant = (4U - out.quadrant) & 3U;
  return out;
}

// atan(t) for 0 <= t <= 1.
inline Big arctangent_unit(const Big& t) {
  // tan(pi/12) = 2 - sqrt(3)
  const auto limit = subtract(integer(2), sqrt3());
  Big base{}, u = t;
  if (magnitude_less(limit, t)) {
    u = divide(subtract(multiply(sqrt3(), t), one()), add(sqrt3(), t));
    base = sixth_pi();
  }
  const auto u2 = multiply(u, u);
  Big power = u, sum = u;
  for (std::uint64_t n = 1; n < 60; ++n) {
    power = negate(multiply(power, u2));
    const auto term = divide(power, integer(2 * n + 1));
    if (negligible(term, sum)) break;
    sum = add(sum, term);
  }
  return add(base, sum);
}

// 2^x - 1
inline Big exp2_minus_one(const Big& x) {
  const auto w = multiply(x, ln2());
  Big term = w, sum = w;
  for (std::uint64_t n = 2; n < 200; ++n) {
    term = divide(multiply(term, w), integer(n));
    if (negligible(term, sum)) break;
    sum = add(sum, term);
  }
  return sum;
}

// 2*atanh(s) / ln 2, the base-2 logarithm of (1+s)/(1-s).
inline Big log2_ratio(const Big& s) {
  const auto s2 = multiply(s, s);
  Big power = s, sum = s;
  for (std::uint64_t n = 1; n < 80; ++n) {
    power = multiply(power, s2);
    const auto term = divide(power, integer(2 * n + 1));
    if (negligible(term, sum)) break;
    sum = add(sum, term);
  }
  sum.e += 1;
  return multiply(sum, inverse_ln2());
}

// log2 of a finite positive operand: exponent + log2 of the significand.
inline Big log2_operand(const detail::Operand& x, bool& exact) {
  exact = x.significand == (std::uint64_t{1} << 63);
  int k = x.exponent;
  Big m{false, 0, x.significand, 0};  // in [1, 2)
  // Keep m within [sqrt(2)/2, sqrt(2)].
  if (x.significand > 0xb504f333f9de6484ULL) { m.e = -1; ++k; }
  const auto s = divide(subtract(m, one()), add(m, one()));
  const auto fraction = s.zero() ? Big{} : log2_ratio(s);
  const auto whole = k ? integer(std::uint64_t(k < 0 ? -std::int64_t(k) : k), k < 0) : Big{};
  return add(whole, fraction);
}

inline Result round(Big v, std::uint16_t control, bool exact) {
  const auto c = std::uint16_t(control | 0x0300U);  // these instructions ignore PC
  if (v.zero()) return {detail::pack(0, 0, v.neg), 0, false};
  detail::Wide w{v.hi >> 1, (v.hi << 63) | (v.lo >> 1)};
  if (!exact || (v.lo & 1U)) w.low |= 1U;
  return detail::finish(w, v.e, v.neg, c);
}

}  // namespace transcendental

// One-operand trigonometric result: the value, whether |x| >= 2^63 (C2), and
// for FSINCOS/FPTAN the second value pushed.
struct Trigonometric {
  Result first, second;
  bool out_of_range = false, pushes = false;
};

enum class Trig { Sine, Cosine, SineCosine, Tangent };

inline Trigonometric trigonometric(Trig op, const Value& bits, std::uint16_t control) {
  using namespace detail;
  namespace t = transcendental;
  Trigonometric out;
  out.pushes = op == Trig::SineCosine || op == Trig::Tangent;
  const auto x = unpack(bits);
  const auto one = pack(kIntegerBit, 0x3fff, false);
  if (x.kind == Kind::Unsupported || x.kind == Kind::Infinity) {
    out.first = out.second = invalid();
    return out;
  }
  if (is_nan(x.kind)) {
    out.first = out.second = nan_result(x, x);
    return out;
  }
  if (x.kind == Kind::Finite && x.exponent >= 63) { out.out_of_range = true; return out; }
  const std::uint16_t denormal = x.denormal ? std::uint16_t(Denormal) : std::uint16_t(0);
  if (denormal && !(control & Denormal)) {
    out.first = out.second = {{}, Denormal, false};
    return out;
  }
  if (x.kind == Kind::Zero) {
    const Result zero{bits, 0, false}, unit{one, 0, false};
    switch (op) {
      case Trig::Sine: out.first = zero; break;
      case Trig::Cosine: out.first = unit; break;
      case Trig::SineCosine: out.first = zero; out.second = unit; break;
      case Trig::Tangent: out.first = zero; out.second = unit; break;
    }
    return out;
  }
  const auto reduced = t::reduce(x);
  t::Big s, c;
  t::sine_cosine(reduced.r, s, c);
  t::Big sine, cosine;
  switch (reduced.quadrant) {
    case 0: sine = s; cosine = c; break;
    case 1: sine = c; cosine = t::negate(s); break;
    case 2: sine = t::negate(s); cosine = t::negate(c); break;
    default: sine = t::negate(c); cosine = s; break;
  }
  const auto finish_one = [&](const t::Big& v) {
    auto r = t::round(v, control, false);
    r.exceptions |= denormal;
    return r;
  };
  switch (op) {
    case Trig::Sine: out.first = finish_one(sine); break;
    case Trig::Cosine: out.first = finish_one(cosine); break;
    case Trig::SineCosine: out.first = finish_one(sine); out.second = finish_one(cosine); break;
    case Trig::Tangent:
      out.first = finish_one(t::divide(sine, cosine));
      out.second = {one, 0, false};
      break;
  }
  return out;
}

// FPATAN: atan(y / x) with the quadrant of (x, y).
inline Result arctangent(const Value& y_bits, const Value& x_bits, std::uint16_t control) {
  using namespace detail;
  namespace t = transcendental;
  const auto y = unpack(y_bits), x = unpack(x_bits);
  if (y.kind == Kind::Unsupported || x.kind == Kind::Unsupported) return invalid();
  if (is_nan(y.kind) || is_nan(x.kind)) return nan_result(y, x);
  const std::uint16_t denormal = (y.denormal || x.denormal) ? std::uint16_t(Denormal) : std::uint16_t(0);
  if (denormal && !(control & Denormal)) return {{}, Denormal, false};
  const auto signed_result = [&](t::Big v) {
    v.neg = y.negative;
    auto r = t::round(v, control, false);
    r.exceptions |= denormal;
    return r;
  };
  if (y.kind == Kind::Zero) {
    if (!x.negative) return {pack(0, 0, y.negative), denormal, false};
    return signed_result(t::pi());
  }
  if (y.kind == Kind::Infinity) {
    if (x.kind == Kind::Infinity) return signed_result(x.negative ? t::three_quarter_pi() : t::quarter_pi());
    return signed_result(t::half_pi());
  }
  if (x.kind == Kind::Zero) return signed_result(t::half_pi());
  if (x.kind == Kind::Infinity) {
    if (!x.negative) return {pack(0, 0, y.negative), denormal, false};
    return signed_result(t::pi());
  }
  const auto ay = t::absolute(t::from(y)), ax = t::absolute(t::from(x));
  t::Big a;
  if (!t::magnitude_less(ax, ay)) a = t::arctangent_unit(t::divide(ay, ax));
  else a = t::subtract(t::half_pi(), t::arctangent_unit(t::divide(ax, ay)));
  if (x.negative) a = t::subtract(t::pi(), a);
  return signed_result(a);
}

// F2XM1: 2^x - 1.
inline Result exp2_minus_one(const Value& bits, std::uint16_t control) {
  using namespace detail;
  namespace t = transcendental;
  const auto x = unpack(bits);
  if (x.kind == Kind::Unsupported) return invalid();
  if (is_nan(x.kind)) return nan_result(x, x);
  if (x.kind == Kind::Zero) return {bits, 0, false};
  if (x.kind == Kind::Infinity)
    return {x.negative ? pack(kIntegerBit, 0x3fff, true) : bits, 0, false};
  const std::uint16_t denormal = x.denormal ? std::uint16_t(Denormal) : std::uint16_t(0);
  if (denormal && !(control & Denormal)) return {{}, Denormal, false};
  // Beyond the defined range |x| <= 1 the FPU returns the operand itself, inexact.
  if (x.exponent > 0 || (x.exponent == 0 && x.significand != kIntegerBit)) return {bits, Precision, false};
  auto r = t::round(t::exp2_minus_one(t::from(x)), control, false);
  r.exceptions |= denormal;
  return r;
}

// FYL2X: y * log2(x); FYL2XP1: y * log2(x + 1).
inline Result y_log2(const Value& x_bits, const Value& y_bits, bool plus_one, std::uint16_t control) {
  using namespace detail;
  namespace t = transcendental;
  const auto x = unpack(x_bits), y = unpack(y_bits);
  if (x.kind == Kind::Unsupported || y.kind == Kind::Unsupported) return invalid();
  if (is_nan(x.kind) || is_nan(y.kind)) return nan_result(x, y);
  const std::uint16_t denormal = (x.denormal || y.denormal) ? std::uint16_t(Denormal) : std::uint16_t(0);
  const auto infinity = [&](bool negative) { return Result{pack(kIntegerBit, 0x7fff, negative), denormal, false}; };
  const auto zero = [&](bool negative) { return Result{pack(0, 0, negative), denormal, false}; };
  if (!plus_one) {
    if (x.negative && x.kind != Kind::Zero) return invalid();
    if (x.kind == Kind::Zero) {
      if (y.kind == Kind::Zero) return invalid();
      if (denormal && !(control & Denormal)) return {{}, Denormal, false};
      if (y.kind == Kind::Infinity) return infinity(!y.negative);
      return {pack(kIntegerBit, 0x7fff, !y.negative), std::uint16_t(DivideByZero | denormal), false};
    }
    if (x.kind == Kind::Infinity) {
      if (y.kind == Kind::Zero) return invalid();
      return infinity(y.negative);
    }
    const bool unit = x.exponent == 0 && x.significand == kIntegerBit;
    if (unit && y.kind == Kind::Infinity) return invalid();
    if (denormal && !(control & Denormal)) return {{}, Denormal, false};
    const bool below_one = x.exponent < 0;
    if (y.kind == Kind::Infinity) return infinity(y.negative != below_one);
    if (unit) return zero(y.negative);
    if (y.kind == Kind::Zero) return zero(y.negative != below_one);
    bool exact = false;
    const auto log = t::log2_operand(x, exact);
    auto r = t::round(t::multiply(t::from(y), log), control, exact);
    r.exceptions |= denormal;
    return r;
  }
  // FYL2XP1. The defined domain is |x| < 1 - sqrt(2)/2; outside it the result
  // is the same formula while 1 + x > 0.
  if (x.kind == Kind::Zero) {
    if (y.kind == Kind::Infinity) return invalid();
    return zero(x.negative != y.negative);
  }
  if (x.kind == Kind::Infinity) {
    if (x.negative || y.kind == Kind::Zero) return invalid();
    return infinity(y.negative);
  }
  const auto xb = t::from(x);
  if (denormal && !(control & Denormal)) return {{}, Denormal, false};
  if (y.kind == Kind::Zero) return zero(y.negative != x.negative);
  // x <= -1 has no logarithm: the FPU returns x itself, inexact.
  if (x.negative && !t::magnitude_less(xb, t::one())) return {x_bits, Precision, false};
  if (y.kind == Kind::Infinity) return infinity(y.negative != x.negative);
  const auto s = t::divide(xb, t::add(t::integer(2), xb));
  auto r = t::round(t::multiply(t::from(y), t::log2_ratio(s)), control, false);
  r.exceptions |= denormal;
  return r;
}

}  // namespace cosmic_pc::x87_numeric
