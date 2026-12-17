#pragma once

#include <mundo_x/infinite_joint_register.hpp>
#include <mundo_x/ether_seed_page.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace reverse_windows::qssd_seed {

inline constexpr std::size_t block_bytes = 4096;
inline constexpr std::size_t min_payload = 3, max_payload = block_bytes / 2;
inline constexpr std::uint64_t system_seed = 0x515353445052494dULL;

namespace detail {

// Journal codec v1. Keep this projection stable when the QRAM implementation
// evolves. As in the QRAM coordinate field, a seed and word index are enough
// to reconstruct the underlying value. The stored index may name the original
// RAM coordinate; it need not equal the destination logical disk coordinate.
enum Basis : std::uint8_t { Periodic = 1, Coordinate = 2 };
using JointRegister = mundo_x::joint_detail::JointRegister;
constexpr std::size_t words = block_bytes / sizeof(std::uint64_t);

inline std::uint64_t coordinate_word(std::uint64_t seed, std::uint64_t index) noexcept {
    return mundo_x::ether_seed_word_v1(seed, index);
}

inline std::uint64_t load_word(const std::uint8_t* data) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::uint64_t result;
    std::memcpy(&result, data, sizeof(result));
    return result;
#else
    std::uint64_t result = 0;
    for (unsigned i = 0; i < 8; ++i) result |= std::uint64_t(data[i]) << (i * 8);
    return result;
#endif
}

inline void store_word(std::uint8_t* data, std::uint64_t value) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::memcpy(data, &value, sizeof(value));
#else
    for (unsigned i = 0; i < 8; ++i) data[i] = std::uint8_t(value >> (i * 8));
#endif
}

inline std::size_t load_short(const std::uint8_t* data) noexcept {
    return data[0] | (std::size_t(data[1]) << 8);
}

inline void store_short(std::uint8_t* data, std::size_t value) noexcept {
    data[0] = std::uint8_t(value);
    data[1] = std::uint8_t(value >> 8);
}

template<typename Word>
std::vector<std::uint8_t> with_corrections(std::vector<std::uint8_t> recipe,
                                          const std::uint8_t* data, Word basis) {
    // Each changed run is first word (LE16), count (LE16), and XOR words
    // (LE64). An empty tail describes an exact seed without corrections.
    JointRegister::Ket differences;
    constexpr auto batch_words = JointRegister::Ket::payload_bytes / sizeof(std::uint64_t);
    static_assert(words % batch_words == 0);
    std::size_t first = 0, header = 0;
    bool changed = false;
    const auto finish_run = [&](std::size_t end) {
        if (!changed) return;
        store_short(recipe.data() + header, first);
        store_short(recipe.data() + header + 2, end - first);
        changed = false;
    };
    for (std::size_t batch = 0; batch < words; batch += batch_words) {
        for (std::size_t i = 0; i < batch_words; ++i)
            store_word(differences.bits.data() + i * 8, basis(batch + i));
        JointRegister::xor_basis_stream(differences.bits.data(), data + batch * 8, differences.bits.size());
        for (std::size_t i = 0; i < batch_words; ++i) {
            const auto difference = load_word(differences.bits.data() + i * 8);
            if (!difference) {
                finish_run(batch + i);
                continue;
            }
            if (!changed) {
                first = batch + i;
                header = recipe.size();
                recipe.resize(header + 4);
                changed = true;
            }
            const auto tail = recipe.size();
            if (tail + 8 > max_payload) return {};
            recipe.resize(tail + 8);
            store_word(recipe.data() + tail, difference);
        }
    }
    finish_run(words);
    return recipe;
}

} // namespace detail

// A confirmed motif can describe a whole range of identical disk blocks.
inline std::vector<std::uint8_t> periodic(const std::uint8_t* data, std::size_t period) {
    std::vector<std::uint8_t> recipe(2 + period);
    recipe[0] = detail::Periodic;
    recipe[1] = std::uint8_t(period);
    std::memcpy(recipe.data() + 2, data, period);
    return recipe;
}

// Preserve the original coordinate in the existing journal v1 encoding.
// No source bytes are trusted here: QssdDisk verifies the whole decoded page
// against its DMA operand before committing a recipe returned by this helper.
inline std::vector<std::uint8_t> from_snapshot(const mundo_x::EtherSeedPageV1& page) {
    using namespace detail;
    if (!page.valid()) return {};
    std::vector<std::uint8_t> recipe(18);
    recipe[0] = Coordinate;
    store_word(recipe.data() + 2, page.seed);
    store_word(recipe.data() + 10, page.first_word);
    for (std::size_t first = 0; first < page.corrections.size();) {
        auto end = first + 1;
        while (end < page.corrections.size() &&
               page.corrections[end].word == page.corrections[end - 1].word + 1) ++end;
        const auto at = recipe.size();
        const auto count = end - first;
        if (4 + count * 8 > max_payload - at) return {};
        recipe.resize(at + 4 + count * 8);
        store_short(recipe.data() + at, page.corrections[first].word);
        store_short(recipe.data() + at + 2, count);
        for (auto i = first; i < end; ++i)
            store_word(recipe.data() + at + 4 + (i - first) * 8, page.corrections[i].xor_word);
        first = end;
    }
    return recipe;
}

// Equality of owned metadata, not equality of the captured operand. A caller
// must validate the first descriptor and compare every covered page's bytes.
inline bool same_snapshot(const mundo_x::EtherSeedPageV1& a,
                          const mundo_x::EtherSeedPageV1& b) noexcept {
    if (a.format != b.format || a.seed != b.seed || a.first_word != b.first_word ||
        a.corrections.size() != b.corrections.size() ||
        a.corrections.size() > mundo_x::EtherSeedPageV1::max_corrections) return false;
    for (std::size_t i = 0; i < a.corrections.size(); ++i)
        if (a.corrections[i].word != b.corrections[i].word ||
            a.corrections[i].xor_word != b.corrections[i].xor_word) return false;
    return true;
}

inline std::vector<std::uint8_t> encode(const std::uint8_t* data, std::uint64_t seed,
                                        std::uint64_t block) {
    using namespace detail;
    const auto first_word = block * words;
    const auto generated = [&](std::size_t i) { return coordinate_word(seed, first_word + i); };
    // A cheap sample screens out dense inputs. A selected recipe is verified
    // across the entire block while building its corrections.
    constexpr std::size_t samples = 16;
    std::size_t generated_matches = 0, votes = 0;
    std::uint64_t majority = 0;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        const auto index = sample * (words - 1) / (samples - 1);
        const auto word = load_word(data + index * 8);
        generated_matches += word == generated(index);
        if (!votes) { majority = word; votes = 1; }
        else if (word == majority) ++votes;
        else --votes;
    }
    std::vector<std::uint8_t> recipe;
    if (generated_matches >= samples / 2) {
        std::vector<std::uint8_t> basis(18);
        basis[0] = Coordinate;
        store_word(basis.data() + 2, seed);
        store_word(basis.data() + 10, first_word);
        recipe = with_corrections(std::move(basis), data, generated);
    }
    if (votes) {
        std::size_t matching = 0;
        for (std::size_t sample = 0; sample < samples; ++sample) {
            const auto index = sample * (words - 1) / (samples - 1);
            matching += load_word(data + index * 8) == majority;
        }
        if (matching >= samples / 2) {
            std::array<std::uint8_t,8> motif{};
            store_word(motif.data(), majority);
            const auto uniform = std::all_of(motif.begin() + 1, motif.end(), [&](auto byte) {
                return byte == motif.front();
            });
            auto constant = with_corrections(periodic(motif.data(), uniform ? 1 : motif.size()),
                data, [majority](std::size_t) { return majority; });
            if (!constant.empty() && (recipe.empty() || constant.size() < recipe.size()))
                recipe = std::move(constant);
        }
    }
    return recipe;
}

inline bool decode(const std::vector<std::uint8_t>& recipe, std::uint8_t* output) noexcept {
    using namespace detail;
    if (recipe.size() < min_payload || recipe.size() > max_payload) return false;
    std::size_t at = 0;
    if (recipe[0] == Periodic) {
        const std::size_t period = recipe[1];
        if (!period || period > 32 || recipe.size() < 2 + period) return false;
        const auto* motif = recipe.data() + 2;
        std::memcpy(output, motif, period);
        for (std::size_t filled = period; filled < block_bytes;) {
            const auto n = std::min(filled, block_bytes - filled);
            std::memcpy(output + filled, output, n);
            filled += n;
        }
        at = 2 + period;
    } else if (recipe[0] == Coordinate) {
        if (recipe[1] || recipe.size() < 18) return false;
        const auto seed = load_word(recipe.data() + 2);
        const auto first = load_word(recipe.data() + 10);
        if (first % words || first > std::numeric_limits<std::uint64_t>::max() - (words - 1))
            return false;
        for (std::size_t i = 0; i < words; ++i)
            store_word(output + i * 8, coordinate_word(seed, first + i));
        at = 18;
    } else return false;

    std::size_t previous_end = 0;
    while (at < recipe.size()) {
        if (recipe.size() - at < 4) return false;
        const auto first = load_short(recipe.data() + at);
        const auto count = load_short(recipe.data() + at + 2);
        at += 4;
        if (first < previous_end || first >= words || !count || count > words - first ||
            count > (recipe.size() - at) / 8) return false;
        JointRegister::xor_basis_stream(output + first * 8, recipe.data() + at, count * 8);
        at += count * 8;
        previous_end = first + count;
    }
    return true;
}

} // namespace reverse_windows::qssd_seed
