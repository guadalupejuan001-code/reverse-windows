#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace cosmic_pc::ram_bus {

#ifndef MUNDO_X_RAM_BUS_BITS
#define MUNDO_X_RAM_BUS_BITS 256
#endif
// A build-time transport choice, not an x86 instruction/atomicity guarantee.
// All translation units in one executable must select the same width.
static_assert(MUNDO_X_RAM_BUS_BITS == 64 || MUNDO_X_RAM_BUS_BITS == 128 ||
              MUNDO_X_RAM_BUS_BITS == 256 || MUNDO_X_RAM_BUS_BITS == 512,
              "RAM bus supports 64, 128, 256 or 512 bits");
inline constexpr std::size_t kBeatBytes = MUNDO_X_RAM_BUS_BITS / 8;
inline constexpr std::size_t kInlineBurstBytes = 128;

// Keep the alpha policy available for controlled comparisons. These options,
// like the width, must be identical in every translation unit of an executable.
// Bulk 64-byte loops stay opt-in until the target host beats its libc mover.
#ifndef MUNDO_X_RAM_BUS512_REFINEMENT
#define MUNDO_X_RAM_BUS512_REFINEMENT 1
#endif
#ifndef MUNDO_X_RAM_BUS512_BULK
#define MUNDO_X_RAM_BUS512_BULK 0
#endif
static_assert(MUNDO_X_RAM_BUS512_REFINEMENT == 0 || MUNDO_X_RAM_BUS512_REFINEMENT == 1);
static_assert(MUNDO_X_RAM_BUS512_BULK == 0 || MUNDO_X_RAM_BUS512_BULK == 1);
inline constexpr bool kRefined512 = MUNDO_X_RAM_BUS512_REFINEMENT != 0;
inline constexpr bool kBulk512 = MUNDO_X_RAM_BUS512_BULK != 0;

// The longest transfer the 512-bit bulk mover carries; a longer one goes to
// the host's copy. Which of the two carries more depends on the host and on
// the size, so a host may measure both and lower this. It selects a mover and
// never the bytes moved. Process-wide, like the width.
inline constexpr std::size_t kBulk512Unlimited = static_cast<std::size_t>(-1);
inline std::atomic<std::size_t> bulk512_limit{kBulk512Unlimited};

namespace detail {
template <std::size_t Bytes>
struct BeatType {
  static_assert(Bytes == 8 || Bytes == 16 || Bytes == 32 || Bytes == 64);
  using type = std::array<std::uint64_t, Bytes / sizeof(std::uint64_t)>;
};

#if defined(__aarch64__) && defined(__ARM_NEON)
template <> struct BeatType<8> { using type = uint8x8_t; };
template <> struct BeatType<16> { using type = uint8x16_t; };
template <> struct BeatType<32> { using type = uint8x16x2_t; };
template <> struct BeatType<64> { using type = uint8x16x4_t; };
#endif

template <std::size_t Bytes>
using Beat = typename BeatType<Bytes>::type;

template <std::size_t Bytes>
inline Beat<Bytes> load(const std::uint8_t* source) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if constexpr (Bytes == 8) return vld1_u8(source);
  else if constexpr (Bytes == 16) return vld1q_u8(source);
  else if constexpr (Bytes == 32) return vld1q_u8_x2(source);
  else return vld1q_u8_x4(source);
#else
  Beat<Bytes> beat;
  std::memcpy(beat.data(), source, Bytes);
  return beat;
#endif
}

template <std::size_t Bytes>
inline void store(std::uint8_t* destination, const Beat<Bytes>& beat) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if constexpr (Bytes == 8) vst1_u8(destination, beat);
  else if constexpr (Bytes == 16) vst1q_u8(destination, beat);
  else if constexpr (Bytes == 32) vst1q_u8_x2(destination, beat);
  else vst1q_u8_x4(destination, beat);
#else
  std::memcpy(destination, beat.data(), Bytes);
#endif
}

template <std::size_t Bytes>
inline Beat<Bytes> apply_basis(Beat<Bytes> data, const Beat<Bytes>& basis) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if constexpr (Bytes == 8) return veor_u8(data, basis);
  else if constexpr (Bytes == 16) return veorq_u8(data, basis);
  else if constexpr (Bytes == 32)
    return {{veorq_u8(data.val[0], basis.val[0]), veorq_u8(data.val[1], basis.val[1])}};
  else return {{veorq_u8(data.val[0], basis.val[0]), veorq_u8(data.val[1], basis.val[1]),
                veorq_u8(data.val[2], basis.val[2]), veorq_u8(data.val[3], basis.val[3])}};
#else
  for (std::size_t lane = 0; lane < data.size(); ++lane) data[lane] ^= basis[lane];
  return data;
#endif
}

// The common 32-byte operand has a fixed number of beats, without a runtime
// loop. Snapshot all beats before storing, including for overlapping buffers.
template <std::size_t Bytes>
inline void transfer32(std::uint8_t* destination, const std::uint8_t* source) noexcept {
  if constexpr (Bytes >= 32) {
    // A 512-bit transport must not widen a 32-byte guest operand. In
    // particular its last byte may be immediately before an unmapped page.
    const auto a = load<32>(source);
    store<32>(destination, a);
  } else if constexpr (Bytes == 16) {
    const auto a = load<Bytes>(source);
    const auto b = load<Bytes>(source + Bytes);
    store<Bytes>(destination, a);
    store<Bytes>(destination + Bytes, b);
  } else {
    const auto a = load<Bytes>(source);
    const auto b = load<Bytes>(source + Bytes);
    const auto c = load<Bytes>(source + 2 * Bytes);
    const auto d = load<Bytes>(source + 3 * Bytes);
    store<Bytes>(destination, a);
    store<Bytes>(destination + Bytes, b);
    store<Bytes>(destination + 2 * Bytes, c);
    store<Bytes>(destination + 3 * Bytes, d);
  }
}

// Both edge operands are entirely inside [source, source + count). Snapshot
// both before either store, so arbitrary short overlap has memmove semantics.
// For 33..63 bytes this is two overlapping 32-byte loads, never two adjacent
// loads which would touch bytes beyond count.
template <std::size_t Bytes>
inline void transfer_edges(std::uint8_t* destination, const std::uint8_t* source,
                           std::size_t count) noexcept {
  const auto first = load<Bytes>(source);
  const auto last = load<Bytes>(source + count - Bytes);
  store<Bytes>(destination, first);
  store<Bytes>(destination + count - Bytes, last);
}

template <class Word>
inline void transfer_scalar_edges(std::uint8_t* destination, const std::uint8_t* source,
                                  std::size_t count) noexcept {
  Word first, last;
  std::memcpy(&first, source, sizeof(Word));
  std::memcpy(&last, source + count - sizeof(Word), sizeof(Word));
  std::memcpy(destination, &first, sizeof(Word));
  std::memcpy(destination + count - sizeof(Word), &last, sizeof(Word));
}

// Precondition: 1 <= count <= 128. No widening of a guest memory access.
inline void transfer512_short(std::uint8_t* destination, const std::uint8_t* source,
                              std::size_t count) noexcept {
  if (count == 64) store<64>(destination, load<64>(source));
  else if (count > 64) transfer_edges<64>(destination, source, count);
  else if (count == 32) store<32>(destination, load<32>(source));
  else if (count > 32) transfer_edges<32>(destination, source, count);
  else if (count >= 16) transfer_edges<16>(destination, source, count);
  else if (count >= 8) transfer_edges<8>(destination, source, count);
  else if (count >= 4) transfer_scalar_edges<std::uint32_t>(destination, source, count);
  else if (count >= 2) transfer_scalar_edges<std::uint16_t>(destination, source, count);
  else *destination = *source;
}

// Experimental bulk path. Each 64-byte chunk is loaded before it is stored;
// direction protects the chunks not loaded yet, including overlap by one byte.
inline void transfer512_bulk(std::uint8_t* destination, const std::uint8_t* source,
                             std::size_t count) noexcept {
  const auto from = reinterpret_cast<std::uintptr_t>(source);
  const auto to = reinterpret_cast<std::uintptr_t>(destination);
  if (to > from && to - from < count) {
    while (count >= 64) {
      count -= 64;
      const auto value = load<64>(source + count);
      store<64>(destination + count, value);
    }
    if (count) transfer512_short(destination, source, count);
  } else {
    while (count >= 64) {
      const auto value = load<64>(source);
      store<64>(destination, value);
      source += 64; destination += 64; count -= 64;
    }
    if (count) transfer512_short(destination, source, count);
  }
}
}  // namespace detail

using Beat = detail::Beat<kBeatBytes>;
inline Beat load_beat(const std::uint8_t* source) noexcept { return detail::load<kBeatBytes>(source); }
inline void store_beat(std::uint8_t* destination, const Beat& beat) noexcept {
  detail::store<kBeatBytes>(destination, beat);
}
inline Beat apply_basis(Beat data, const Beat& basis) noexcept {
  return detail::apply_basis<kBeatBytes>(data, basis);
}
static_assert(sizeof(Beat) == kBeatBytes);

// The RAM authority validates and commits the whole range. This transport only
// moves payload: it adds no locks, caches, backing storage or wider guest access.
template <std::size_t Bytes>
inline void transfer_width(std::uint8_t* destination, const std::uint8_t* source,
                           std::size_t count) noexcept {
  static_assert(Bytes == 8 || Bytes == 16 || Bytes == 32 || Bytes == 64);
  if (!count || destination == source) return;
  // Keep the frequent exact32 operand ahead of the variable512 dispatcher.
  // The requested access is still32 bytes in every selected transport width.
  if (count == 32) {
    detail::transfer32<Bytes>(destination, source);
    return;
  }
  if constexpr (Bytes == 64 && kRefined512) {
    if (count <= kInlineBurstBytes) detail::transfer512_short(destination, source, count);
    else if constexpr (kBulk512) {
      if (count <= bulk512_limit.load(std::memory_order_relaxed))
        detail::transfer512_bulk(destination, source, count);
      else std::memmove(destination, source, count);
    } else std::memmove(destination, source, count);
    return;
  }
  if (count <= Bytes) {
    if (count == Bytes) detail::store<Bytes>(destination, detail::load<Bytes>(source));
    else std::memmove(destination, source, count);
    return;
  }

  // A short burst can carry eight guest XMM stores. Leave longer contiguous
  // copies to the host's bulk mover.
  // Keep this threshold identical in every width build for fair comparisons.
  const auto from = reinterpret_cast<std::uintptr_t>(source);
  const auto to = reinterpret_cast<std::uintptr_t>(destination);
  if (count > kInlineBurstBytes || (to > from && to - from < count)) {
    std::memmove(destination, source, count);
    return;
  }
  while (count >= Bytes) {
    detail::store<Bytes>(destination, detail::load<Bytes>(source));
    source += Bytes;
    destination += Bytes;
    count -= Bytes;
  }
  if (count) std::memmove(destination, source, count);
}

// The immutable coefficient basis must not alias destination. Source and
// destination may be identical or disjoint, as in EtherStateRam's dense path.
template <std::size_t Bytes>
inline void transfer_with_basis_width(std::uint8_t* destination, const std::uint8_t* source,
                                     const std::uint8_t* basis, std::size_t count) noexcept {
  static_assert(Bytes == 8 || Bytes == 16 || Bytes == 32 || Bytes == 64);
  if constexpr (Bytes == 64 && kRefined512) {
    // Scalar guest operands must not pay the64/32/16/8 remainder dispatch.
    // Each load remains bounded by count, including a guard-page tail.
    if (count < 8) {
      if (count >= 4) {
        std::uint32_t data, mask;
        std::memcpy(&data, source, 4); std::memcpy(&mask, basis, 4);
        data ^= mask; std::memcpy(destination, &data, 4);
        source += 4; basis += 4; destination += 4; count -= 4;
      }
      if (count >= 2) {
        std::uint16_t data, mask;
        std::memcpy(&data, source, 2); std::memcpy(&mask, basis, 2);
        data ^= mask; std::memcpy(destination, &data, 2);
        source += 2; basis += 2; destination += 2; count -= 2;
      }
      if (count) *destination = *source ^ *basis;
      return;
    }
  }
  while (count >= Bytes) {
    detail::store<Bytes>(destination,
        detail::apply_basis<Bytes>(detail::load<Bytes>(source), detail::load<Bytes>(basis)));
    source += Bytes;
    destination += Bytes;
    basis += Bytes;
    count -= Bytes;
  }
  if constexpr (Bytes == 64 && kRefined512) {
    // A 32..63-byte remainder still has a real 32-byte vector operation. The
    // alpha 512 policy fell directly into scalar uint64_t operations here.
    if (count >= 32) {
      const auto value = detail::apply_basis<32>(detail::load<32>(source), detail::load<32>(basis));
      detail::store<32>(destination, value);
      source += 32; destination += 32; basis += 32; count -= 32;
    }
    if (count >= 16) {
      const auto value = detail::apply_basis<16>(detail::load<16>(source), detail::load<16>(basis));
      detail::store<16>(destination, value);
      source += 16; destination += 16; basis += 16; count -= 16;
    }
    if (count >= 8) {
      const auto value = detail::apply_basis<8>(detail::load<8>(source), detail::load<8>(basis));
      detail::store<8>(destination, value);
      source += 8; destination += 8; basis += 8; count -= 8;
    }
  }
  while (count >= sizeof(std::uint64_t)) {
    std::uint64_t word, coefficient;
    std::memcpy(&word, source, sizeof(word));
    std::memcpy(&coefficient, basis, sizeof(coefficient));
    word ^= coefficient;
    std::memcpy(destination, &word, sizeof(word));
    source += sizeof(word);
    destination += sizeof(word);
    basis += sizeof(word);
    count -= sizeof(word);
  }
  for (std::size_t byte = 0; byte < count; ++byte) destination[byte] = source[byte] ^ basis[byte];
}

inline void transfer(std::uint8_t* destination, const std::uint8_t* source,
                     std::size_t count) noexcept {
  transfer_width<kBeatBytes>(destination, source, count);
}
inline void transfer_with_basis(std::uint8_t* destination, const std::uint8_t* source,
                                const std::uint8_t* basis, std::size_t count) noexcept {
  transfer_with_basis_width<kBeatBytes>(destination, source, basis, count);
}

}  // namespace cosmic_pc::ram_bus
