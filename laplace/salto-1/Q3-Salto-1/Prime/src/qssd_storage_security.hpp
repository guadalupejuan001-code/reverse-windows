#pragma once

#include "ether_coordinate_field.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace reverse_windows::qssd_storage_security {

struct ReceiveResponse {
    static constexpr std::size_t protocol_list_header = 8;
    static constexpr std::size_t maximum_bytes = protocol_list_header + 1;
    std::size_t bytes;
    std::uint8_t protocol_count = 0;

    void project(std::uint8_t* out, std::size_t count) const noexcept {
        if (!count) return;
        mundo_x::EtherCoordinateRule{}.read(0, out, count);
        if (count >= protocol_list_header) out[protocol_list_header - 1] = protocol_count;
    }
};

inline std::optional<ReceiveResponse> receive(std::uint8_t protocol, std::uint16_t page) noexcept {
    if (protocol != 0) return std::nullopt; // Security Protocol Information.
    switch (page) {
    case 0: return ReceiveResponse{ReceiveResponse::maximum_bytes, 1}; // Only protocol 00h.
    case 1: return ReceiveResponse{4}; // No device certificates.
    default: return std::nullopt;
    }
}

} // namespace reverse_windows::qssd_storage_security
