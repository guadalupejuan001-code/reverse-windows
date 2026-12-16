#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace reverse_windows::ata_identify {
using Data = std::array<std::uint8_t,512>;

inline void word(Data& data, unsigned index, std::uint16_t value) noexcept {
    data[index * 2] = static_cast<std::uint8_t>(value);
    data[index * 2 + 1] = static_cast<std::uint8_t>(value >> 8);
}

inline void text(Data& data, unsigned start, unsigned words, std::string_view value) noexcept {
    for (unsigned i = 0; i < words * 2; ++i)
        data[start * 2 + (i ^ 1U)] = i < value.size() ? static_cast<std::uint8_t>(value[i]) : ' ';
}

inline void capacity(Data& data, std::uint64_t sectors) noexcept {
    const auto lba28 = std::min<std::uint64_t>(sectors,0x0fffffff);
    word(data,60,static_cast<std::uint16_t>(lba28));
    word(data,61,static_cast<std::uint16_t>(lba28 >> 16));
    for (unsigned n = 0; n < 4; ++n) word(data,100 + n,static_cast<std::uint16_t>(sectors >> (16 * n)));
}

inline void checksum(Data& data) noexcept {
    data[510] = 0xa5;
    data[511] = 0;
    std::uint8_t sum = 0;
    for (const auto byte : data) sum = static_cast<std::uint8_t>(sum + byte);
    data[511] = static_cast<std::uint8_t>(-sum);
}
} // namespace reverse_windows::ata_identify
