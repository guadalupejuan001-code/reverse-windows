#pragma once

#include "../../src/c08_gpu_protocol.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

// The current C08 renderer consumes ordered position/color triangles. This
// assembler lowers the supported IA subset to that format without changing
// the guest/host command ABI. It deliberately rejects out-of-range fetches;
// that strict development profile is not full Direct3D IA conformance.
namespace prime_ia {

constexpr std::size_t slot_count = 32;

struct Buffer {
    const std::uint8_t* data = nullptr;
    std::size_t bytes = 0;
    std::uint32_t offset = 0, stride = 0;
};

struct Element {
    std::uint32_t slot = 0, offset = 0;
    bool per_instance = false;
    std::uint32_t step_rate = 0;
};

struct Draw {
    std::uint32_t count = 0, instances = 1, first = 0;
    std::int32_t base_vertex = 0;
    std::uint32_t first_instance = 0;
    // Zero selects non-indexed drawing. Other supported values are 2 and 4.
    std::uint32_t index_bytes = 0;
};

enum class Result { complete, invalid_range, unsupported, too_large };

inline const std::uint8_t* fetch(const Buffer& buffer, const Element& element,
                                std::uint64_t vertex, std::uint32_t instance,
                                std::uint32_t first_instance, std::size_t width) noexcept {
    // D3D11.3 functional specification 8.4.1/8.6.1: StartInstanceLocation
    // selects the initial record; the step counter starts anew for this draw.
    // Step rate zero keeps that record for every instance. A zero stride
    // likewise reuses one element, including for ordinary vertex data.
    const std::uint64_t record = element.per_instance
        ? std::uint64_t(first_instance) + (element.step_rate ? instance / element.step_rate : 0)
        : vertex;
    if (record > UINT32_MAX || !buffer.data || buffer.offset > buffer.bytes) return nullptr;
    auto remaining = buffer.bytes - buffer.offset;
    if (element.offset > remaining || width > remaining - element.offset) return nullptr;
    remaining -= element.offset + width;
    // Divide before multiplying so even UINT32_MAX offsets/strides cannot
    // overflow into an in-bounds pointer on a malformed draw.
    if (buffer.stride && record > remaining / buffer.stride) return nullptr;
    return buffer.data + buffer.offset + element.offset + static_cast<std::size_t>(record) * buffer.stride;
}

inline Result append(std::vector<RwGpuVertex>& output, const std::array<Buffer, slot_count>& buffers,
                     const Element& position, const Element& color, const Buffer& indices,
                     const Draw& draw) {
    if (!draw.count || !draw.instances) return Result::complete;
    if (draw.count % 3 || position.slot >= buffers.size() || color.slot >= buffers.size() ||
        (!position.per_instance && position.step_rate) || (!color.per_instance && color.step_rate) ||
        (position.slot == color.slot && (position.per_instance != color.per_instance ||
                                         position.step_rate != color.step_rate)))
        return Result::unsupported;
    const std::uint64_t total = std::uint64_t(draw.count) * draw.instances;
    if (output.size() > RWGPU_MAX_VERTICES || total > RWGPU_MAX_VERTICES - output.size())
        return Result::too_large;
    if (std::uint64_t(draw.first) + draw.count - 1 > UINT32_MAX) return Result::invalid_range;
    if (draw.index_bytes) {
        if (draw.index_bytes != 2 && draw.index_bytes != 4) return Result::unsupported;
        if (!indices.data || indices.offset % draw.index_bytes || indices.offset > indices.bytes)
            return Result::invalid_range;
        const auto available = (indices.bytes - indices.offset) / draw.index_bytes;
        if (draw.first > available || draw.count > available - draw.first) return Result::invalid_range;
    }

    // Stage the complete draw. An invalid last index/instance cannot append a
    // prefix, pair a depth resource or mark the caller's render target dirty.
    // vector insertion also retains its strong guarantee for these POD records.
    std::vector<RwGpuVertex> staged;
    staged.reserve(static_cast<std::size_t>(total));
    for (std::uint32_t instance = 0; instance < draw.instances; ++instance) {
        for (std::uint32_t item = 0; item < draw.count; ++item) {
            std::int64_t vertex = std::uint64_t(draw.first) + item;
            if (draw.index_bytes) {
                const auto* index = indices.data + indices.offset +
                    (std::size_t(draw.first) + item) * draw.index_bytes;
                std::uint32_t value = std::uint32_t(index[0]) | (std::uint32_t(index[1]) << 8);
                if (draw.index_bytes == 4)
                    value |= (std::uint32_t(index[2]) << 16) | (std::uint32_t(index[3]) << 24);
                vertex = std::int64_t(value) + draw.base_vertex;
                if (vertex < 0 || vertex > UINT32_MAX) return Result::invalid_range;
            }
            const auto* xyz = fetch(buffers[position.slot], position, vertex, instance, draw.first_instance, 16);
            const auto* rgba = fetch(buffers[color.slot], color, vertex, instance, draw.first_instance, 4);
            if (!xyz || !rgba) return Result::invalid_range;
            RwGpuVertex assembled{};
            std::memcpy(&assembled.x, xyz, 16);
            std::memcpy(&assembled.rgba, rgba, 4);
            staged.push_back(assembled);
        }
    }
    output.insert(output.end(), staged.begin(), staged.end());
    return Result::complete;
}

} // namespace prime_ia
