#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace reverse_windows::vram_bus {

// Logical payload transport, not GDDR channels or physical host bandwidth.
// One complete operand snapshots 64 bytes before storing. On ARM64 this is four
// 128-bit NEON vectors. Keep long copies on the tuned host bulk mover: forcing
// every multi-MiB DMA through a scalar packet loop would add avoidable overhead.
inline constexpr std::size_t kBeatBytes = 64;
inline constexpr std::size_t kInlineBurstBytes = 128;
#ifndef REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT
#define REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT 1
#endif
#ifndef REVERSE_WINDOWS_VRAM_BUS512_BULK
#define REVERSE_WINDOWS_VRAM_BUS512_BULK 0
#endif
static_assert(REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT == 0 || REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT == 1);
static_assert(REVERSE_WINDOWS_VRAM_BUS512_BULK == 0 || REVERSE_WINDOWS_VRAM_BUS512_BULK == 1);
inline constexpr bool kRefined512 = REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT != 0;
inline constexpr bool kBulk512 = REVERSE_WINDOWS_VRAM_BUS512_BULK != 0;

// The longest payload the 512-bit bulk mover carries; a longer one goes to the
// host's copy. A host may measure both and lower it. It selects a mover and
// never the bytes moved. Process-wide.
inline constexpr std::size_t kBulk512Unlimited = static_cast<std::size_t>(-1);
inline std::atomic<std::size_t> bulk512_limit{kBulk512Unlimited};
inline bool carries512(std::size_t count) noexcept {
  if (count <= kInlineBurstBytes) return true;
  if constexpr (kBulk512) return count <= bulk512_limit.load(std::memory_order_relaxed);
  else return false;
}

struct Stats {
  // Logical payload bytes, not physical register traffic. Edge operands may
  // overlap inside count: duplicate loads are never counted as extra payload.
  std::uint64_t calls = 0, bytes = 0, beat512_bytes = 0, tail_bytes = 0;
  std::uint64_t bulk_bytes = 0, overlap_bytes = 0, baseline_bytes = 0;
};

namespace detail {
template<std::size_t Bytes> struct OperandType {
  using type = std::array<std::uint64_t, Bytes / sizeof(std::uint64_t)>;
};
#if defined(__aarch64__) && defined(__ARM_NEON)
template<> struct OperandType<8> { using type = uint8x8_t; };
template<> struct OperandType<16> { using type = uint8x16_t; };
template<> struct OperandType<32> { using type = uint8x16x2_t; };
template<> struct OperandType<64> { using type = uint8x16x4_t; };
#endif
template<std::size_t Bytes> using Operand = typename OperandType<Bytes>::type;
template<std::size_t Bytes>
inline Operand<Bytes> load_operand(const std::uint8_t* source) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if constexpr (Bytes == 8) return vld1_u8(source);
  else if constexpr (Bytes == 16) return vld1q_u8(source);
  else if constexpr (Bytes == 32) return vld1q_u8_x2(source);
  else return vld1q_u8_x4(source);
#else
  Operand<Bytes> value; std::memcpy(value.data(), source, Bytes); return value;
#endif
}
template<std::size_t Bytes>
inline void store_operand(std::uint8_t* target, const Operand<Bytes>& value) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if constexpr (Bytes == 8) vst1_u8(target, value);
  else if constexpr (Bytes == 16) vst1q_u8(target, value);
  else if constexpr (Bytes == 32) vst1q_u8_x2(target, value);
  else vst1q_u8_x4(target, value);
#else
  std::memcpy(target, value.data(), Bytes);
#endif
}
using Beat = Operand<64>;
inline Beat load(const std::uint8_t* source) noexcept { return load_operand<64>(source); }
inline void store(std::uint8_t* target, const Beat& value) noexcept { store_operand<64>(target, value); }
static_assert(sizeof(Beat) == kBeatBytes);

template<std::size_t Bytes>
inline void copy_edges(std::uint8_t* target, const std::uint8_t* source, std::size_t count) noexcept {
  const auto first = load_operand<Bytes>(source);
  const auto last = load_operand<Bytes>(source + count - Bytes);
  store_operand<Bytes>(target, first);
  store_operand<Bytes>(target + count - Bytes, last);
}
template<class Word>
inline void copy_scalar_edges(std::uint8_t* target, const std::uint8_t* source, std::size_t count) noexcept {
  Word first, last;
  std::memcpy(&first, source, sizeof(Word));
  std::memcpy(&last, source + count - sizeof(Word), sizeof(Word));
  std::memcpy(target, &first, sizeof(Word));
  std::memcpy(target + count - sizeof(Word), &last, sizeof(Word));
}
// 1..128 bytes. In particular 33..63 snapshots two overlapping 32-byte
// operands before storing, and 65..127 does the same with 64-byte operands.
inline void copy_short(std::uint8_t* target, const std::uint8_t* source, std::size_t count) noexcept {
  if (count == 64) store(target, load(source));
  else if (count > 64) copy_edges<64>(target, source, count);
  else if (count == 32) store_operand<32>(target, load_operand<32>(source));
  else if (count > 32) copy_edges<32>(target, source, count);
  else if (count >= 16) copy_edges<16>(target, source, count);
  else if (count >= 8) copy_edges<8>(target, source, count);
  else if (count >= 4) copy_scalar_edges<std::uint32_t>(target, source, count);
  else if (count >= 2) copy_scalar_edges<std::uint16_t>(target, source, count);
  else *target = *source;
}
inline void copy_bulk(std::uint8_t* target, const std::uint8_t* source, std::size_t count) noexcept {
  const auto from = reinterpret_cast<std::uintptr_t>(source);
  const auto to = reinterpret_cast<std::uintptr_t>(target);
  if (to > from && to - from < count) {
    while (count >= 64) {
      count -= 64;
      const auto value = load(source + count);
      store(target + count, value);
    }
    if (count) copy_short(target, source, count);
  } else {
    while (count >= 64) {
      const auto value = load(source);
      store(target, value);
      source += 64; target += 64; count -= 64;
    }
    if (count) copy_short(target, source, count);
  }
}

} // namespace detail

// Payload-only entry for matched benchmarks (or callers that account outside
// the copy). It has no counters. Both enabled and disabled policies use it.
inline void transfer_payload(std::uint8_t* target, const std::uint8_t* source, std::size_t count,
                             bool enabled = true) noexcept {
  if (!count || target == source) return;
  if (!enabled) { std::memmove(target, source, count); return; }
  if constexpr (kRefined512) {
    if (count <= kInlineBurstBytes) detail::copy_short(target, source, count);
    else if (carries512(count)) detail::copy_bulk(target, source, count);
    else std::memmove(target, source, count);
  } else {
    // Alpha v1 payload policy, without its accounting, for an isolated A/B.
    if (count == kBeatBytes) detail::store(target, detail::load(source));
    else std::memmove(target, source, count);
  }
}

inline void transfer(std::uint8_t* target, const std::uint8_t* source, std::size_t count,
                     Stats& stats, bool enabled = true) noexcept {
  if (!count || target == source) return;
  ++stats.calls; stats.bytes += count;
  transfer_payload(target, source, count, enabled);
  if (!enabled) stats.baseline_bytes += count;
  else if (kRefined512 && carries512(count)) {
    stats.beat512_bytes += count - count % kBeatBytes;
    stats.tail_bytes += count % kBeatBytes;
  } else if (count == kBeatBytes) stats.beat512_bytes += count;
  else stats.bulk_bytes += count;
}

} // namespace reverse_windows::vram_bus
