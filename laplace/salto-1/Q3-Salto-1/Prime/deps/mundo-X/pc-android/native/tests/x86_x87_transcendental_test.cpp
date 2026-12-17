// FSIN, FCOS, FSINCOS, FPTAN, FPATAN, F2XM1, FYL2X and FYL2XP1 against this
// host's own x87 unit. Intel documents an error under one unit in the last
// place for these instructions; the guest's value must stay within two of
// the processor's, its exception flags must be the processor's, and a large
// trigonometric argument must reduce with the FPU's 66-bit pi like the
// processor. The host is the reference only; it never runs guest work.
#include <iostream>

#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__) && \
    (defined(__GNUC__) || defined(__clang__))

#include "../x86_x87_transcendental.hpp"

#include <cmath>
#include <cpuid.h>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>

namespace {
using namespace cosmic_pc::x87_numeric;

Value bits_of(long double x) { Value v{}; std::memcpy(v.data(), &x, 10); return v; }

struct Native { Value a, b; unsigned short status; };

// Not inlined: the asm resets the x87 stack, which must hold no compiler value.
__attribute__((noinline)) Native native(int op, long double x, long double y, unsigned short control) {
  Native n{};
  long double first = 0, second = 0;
  unsigned short status = 0;
  __asm__ volatile("fninit; fldcw %0" :: "m"(control) : "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
  switch (op) {
    case 0: __asm__ volatile("fldt %2; fsin; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(x)); break;
    case 1: __asm__ volatile("fldt %2; fcos; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(x)); break;
    case 2: __asm__ volatile("fldt %3; fsincos; fnstsw %2; fstpt %0; fstpt %1" : "=m"(second), "=m"(first), "=m"(status) : "m"(x)); break;
    case 3: __asm__ volatile("fldt %3; fptan; fnstsw %2; fstpt %0; fstpt %1" : "=m"(second), "=m"(first), "=m"(status) : "m"(x)); break;
    case 4: __asm__ volatile("fldt %2; fldt %3; fpatan; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(y), "m"(x)); break;
    case 5: __asm__ volatile("fldt %2; f2xm1; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(x)); break;
    case 6: __asm__ volatile("fldt %2; fldt %3; fyl2x; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(y), "m"(x)); break;
    case 7: __asm__ volatile("fldt %2; fldt %3; fyl2xp1; fnstsw %1; fstpt %0" : "=m"(first), "=m"(status) : "m"(y), "m"(x)); break;
  }
  __asm__ volatile("fninit" ::: "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
  n.a = bits_of(first);
  n.b = bits_of(second);
  n.status = status;
  return n;
}

long long ulps(const Value& a, const Value& b) {
  if ((a[9] & 0x80) != (b[9] & 0x80)) return a == b ? 0 : (1LL << 40);
  const auto magnitude = [](const Value& v) {
    const unsigned exponent = v[8] | ((v[9] & 0x7f) << 8);
    unsigned long long significand;
    std::memcpy(&significand, v.data(), 8);
    return (__int128)exponent * ((__int128)1 << 63) + (significand & 0x7fffffffffffffffULL);
  };
  __int128 d = magnitude(a) - magnitude(b);
  if (d < 0) d = -d;
  return d > (1LL << 40) ? (1LL << 40) : (long long)d;
}

}  // namespace

int main() {
  unsigned leaf = 0, vendor[3]{};
  __get_cpuid(0, &leaf, &vendor[0], &vendor[2], &vendor[1]);
  if (std::memcmp(vendor, "GenuineIntel", 12) != 0) {
    std::cout << "SKIP: the x87 oracle needs an Intel processor\n";
    return 77;
  }
  const char* names[] = {"FSIN", "FCOS", "FSINCOS", "FPTAN", "FPATAN", "F2XM1", "FYL2X", "FYL2XP1"};
  std::mt19937_64 rng(0x78373837);
  long long exact = 0, total = 0, worst = 0;
  try {
    for (int op = 0; op < 8; ++op) {
      for (int i = 0; i < 20000; ++i) {
        std::uniform_real_distribution<double> u(-1, 1);
        int scale = int(rng() % 40) - 20;
        if (op <= 3) scale = rng() % 4 == 0 ? int(rng() % 64) : int(rng() % 70) - 66;
        long double x = std::ldexp((long double)u(rng) + (long double)u(rng) * 1e-17L, scale);
        const long double y = std::ldexp((long double)u(rng), int(rng() % 40) - 20);
        if (op == 5) x = (long double)u(rng) * (rng() % 3 ? 1 : std::ldexp(1.0L, -int(rng() % 60)));
        if (op == 6) x = std::fabs(x);
        if (op == 7) x = (long double)u(rng) * 0.29L * (rng() % 3 ? 1 : std::ldexp(1.0L, -int(rng() % 60)));
        const unsigned short control = std::uint16_t(0x037f | ((rng() % 4) << 10));
        const auto host = native(op, x, y, control);
        const auto X = bits_of(x), Y = bits_of(y);
        Result first, second;
        bool out_of_range = false;
        switch (op) {
          case 0: case 1: case 2: case 3: {
            const Trig kind[] = {Trig::Sine, Trig::Cosine, Trig::SineCosine, Trig::Tangent};
            const auto t = trigonometric(kind[op], X, control);
            first = t.first; second = t.second; out_of_range = t.out_of_range;
            break;
          }
          case 4: first = arctangent(Y, X, control); break;
          case 5: first = exp2_minus_one(X, control); break;
          case 6: first = y_log2(X, Y, false, control); break;
          default: first = y_log2(X, Y, true, control); break;
        }
        if (out_of_range != ((host.status & 0x0400) != 0))
          throw std::runtime_error(std::string(names[op]) + " disagrees on the C2 out-of-range report");
        if (out_of_range) continue;
        auto d = ulps(first.value, host.a);
        if (op == 2 || op == 3) d = std::max(d, ulps(second.value, host.b));
        const auto flags = std::uint16_t((first.exceptions | (op == 2 ? second.exceptions : 0)) & 0x3f);
        if (d > 2) throw std::runtime_error(std::string(names[op]) + " is more than 2 ulps from the processor");
        if (flags != (host.status & 0x3f))
          throw std::runtime_error(std::string(names[op]) + " raised different exception flags");
        ++total;
        exact += d == 0;
        worst = std::max(worst, d);
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "X87_TRANSCENDENTAL_FAIL " << error.what() << '\n';
    return 1;
  }
  std::cout << "X87_TRANSCENDENTAL_PASS cases=" << total << " bit_exact=" << exact
            << " worst_ulps=" << worst << " vendor=GenuineIntel\n";
  return 0;
}

#else

int main() {
  std::cout << "SKIP: the x87 oracle needs an x86-64 Linux host.\n";
  return 77;
}

#endif
