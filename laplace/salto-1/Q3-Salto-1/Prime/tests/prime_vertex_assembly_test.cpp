#include "../guest/windows/prime_vertex_assembly.h"
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace {
using prime_ia::Buffer;
using prime_ia::Draw;
using prime_ia::Element;
using prime_ia::Result;

const std::array<RwGpuVertex, 6> geometry{{
    {-1.f, -1.f, .5f, 1.f, 0x800000ff}, {1.f, -1.f, .5f, 1.f, 0x8000ff00},
    {0.f, 1.f, .5f, 1.f, 0x80ff0000}, {-.5f, -.5f, .25f, 1.f, 0x400000ff},
    {.5f, -.5f, .25f, 1.f, 0x4000ff00}, {0.f, .5f, .25f, 1.f, 0x40ff0000}}};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Container>
Buffer bytes(const Container& values, std::uint32_t offset = 0, std::uint32_t stride = 0) {
    return {reinterpret_cast<const std::uint8_t*>(values.data()), values.size() * sizeof(values[0]), offset, stride};
}

bool same(const std::vector<RwGpuVertex>& a, const std::vector<RwGpuVertex>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
}

void exercise() {
    std::array<Buffer, prime_ia::slot_count> buffers{};
    buffers[0] = bytes(geometry, 0, sizeof(RwGpuVertex));
    const Element position{0, 0, false, 0}, color{0, 16, false, 0};
    std::vector<RwGpuVertex> output;
    const std::vector<RwGpuVertex> full(geometry.begin(), geometry.end());
    const auto append = [&](const Draw& draw, const Buffer& indices = {}) {
        return prime_ia::append(output, buffers, position, color, indices, draw);
    };
    require(append({3, 1, 0}) == Result::complete && append({3, 1, 3}) == Result::complete && same(output, full),
            "non-indexed draws must preserve order across batching");

    output.clear();
    const std::array<std::uint16_t, 8> r16{{55, 66, 2, 0, 1, 5, 3, 4}};
    require(append({6, 1, 1, 0, 0, 2}, bytes(r16, 2)) == Result::complete &&
            same(output, {geometry[2], geometry[0], geometry[1], geometry[5], geometry[3], geometry[4]}),
            "R16 index offset and first-index must both apply");

    output.clear();
    const std::array<std::uint32_t, 4> r32{{0, 4, 5, 6}};
    require(append({3, 1, 0, -4, 0, 4}, bytes(r32, 4)) == Result::complete &&
            same(output, {geometry[0], geometry[1], geometry[2]}), "signed negative base vertex");
    output.clear();
    require(append({3, 2, 3}) == Result::complete &&
            same(output, {geometry[3], geometry[4], geometry[5], geometry[3], geometry[4], geometry[5]}),
            "instanced vertices must restart for each instance");
    output.clear();
    require(append({3, 2, 1, -1, 0, 2}, bytes(std::array<std::uint16_t, 4>{{99, 3, 1, 2}})) == Result::complete &&
            same(output, {geometry[2], geometry[0], geometry[1], geometry[2], geometry[0], geometry[1]}),
            "indexed instances must restart index traversal");

    // Position and color can come from independent slots and strides. The
    // expected sequence intentionally distinguishes start + floor(i/rate)
    // from floor((start + i)/rate), a common base-instance implementation bug.
    const std::array<std::uint32_t, 5> colors{{0, 0x11223344, 0xaabbccdd, 0x98765432, 0xffffffff}};
    buffers[7] = bytes(colors, 0, 4);
    const Element instanced_color{7, 0, true, 2};
    output.clear();
    require(prime_ia::append(output, buffers, position, instanced_color, {}, {3, 3, 0, 0, 1}) == Result::complete,
            "split per-instance color stream");
    std::vector<RwGpuVertex> instanced;
    for (auto rgba : {colors[1], colors[1], colors[2]}) {
        for (std::size_t i = 0; i < 3; ++i) {
            auto v = geometry[i];
            v.rgba = rgba;
            instanced.push_back(v);
        }
    }
    require(same(output, instanced), "instance step two with nonzero first instance");
    output.clear();
    require(prime_ia::append(output, buffers, position, Element{7, 0, true, 0}, {}, {3, 2, 0, 0, 2}) == Result::complete,
            "zero step rate must be supported");
    require(output.size() == 6 && std::all_of(output.begin(), output.end(), [&](auto v) { return v.rgba == colors[2]; }),
            "zero instance step must hold StartInstanceLocation");

    const std::array<float, 4> constant_position{{.25f, -.5f, .75f, 1.f}};
    buffers[3] = bytes(constant_position);
    output.clear();
    require(prime_ia::append(output, buffers, Element{3, 0, false, 0}, color, {}, {3, 1, 3}) == Result::complete &&
            std::all_of(output.begin(), output.end(), [](auto v) { return v.x == .25f && v.y == -.5f && v.z == .75f && v.w == 1.f; }),
            "zero vertex stride reuses constant position");

    output = full;
    const auto reject = [&](Result expected, const Draw& draw, const Buffer& indices = {}) {
        require(append(draw, indices) == expected, "unexpected rejection code");
        require(same(output, full), "rejected draw appended a partial prefix");
    };
    const std::array<std::uint16_t, 3> bad_index{{0, 1, 6}};
    reject(Result::invalid_range, {3, 1, 0, 0, 0, 2}, bytes(bad_index));
    reject(Result::invalid_range, {3, 1, 0, -1, 0, 2}, bytes(bad_index));
    reject(Result::invalid_range, {3, 1, 0, 0, 0, 2}, bytes(bad_index, 1));
    reject(Result::invalid_range, {3, 1, 1, 0, 0, 2}, bytes(bad_index));
    reject(Result::invalid_range, {3, 1, UINT32_MAX, 0, 0, 2}, bytes(bad_index));
    reject(Result::invalid_range, {3, 1, UINT32_MAX});
    const std::array<std::uint32_t, 3> overflowing_indices{{0, 1, UINT32_MAX}};
    reject(Result::invalid_range, {3, 1, 0, 1, 0, 4}, bytes(overflowing_indices));
    reject(Result::too_large, {3, UINT32_MAX});
    reject(Result::unsupported, {4, 1});
    reject(Result::unsupported, {3, 1, 0, 0, 0, 1});
    require(append({0, UINT32_MAX, UINT32_MAX}) == Result::complete && same(output, full), "zero vertices no-op");
    require(append({UINT32_MAX, 0, UINT32_MAX}) == Result::complete && same(output, full), "zero instances no-op");
    require(prime_ia::append(output, buffers, position, Element{7, 0, true, 1}, {}, {3, 3, 0, 0, 3}) == Result::invalid_range &&
            same(output, full), "invalid final instance must not append earlier instances");

    // A mathematically overflowing instance record is rejected even if a
    // constant stride would otherwise keep its byte fetch inside the buffer.
    buffers[7].stride = 0;
    require(prime_ia::append(output, buffers, position, Element{7, 0, true, 1}, {}, {3, 2, 0, 0, UINT32_MAX}) ==
            Result::invalid_range && same(output, full), "instance overflow");
    buffers[0].stride = UINT32_MAX;
    reject(Result::invalid_range, {3, 1, 1});
    buffers[0] = bytes(geometry, UINT32_MAX, sizeof(RwGpuVertex));
    reject(Result::invalid_range, {3, 1});
    buffers[0] = bytes(geometry, 0, sizeof(RwGpuVertex));
    require(prime_ia::append(output, buffers, Element{0, UINT32_MAX, false, 0}, color, {}, {3, 1}) ==
            Result::invalid_range && same(output, full), "attribute offset overflow");
    require(prime_ia::append(output, buffers, position, Element{0, 16, true, 1}, {}, {3, 1}) ==
            Result::unsupported && same(output, full), "inconsistent slot classifications");
    require(prime_ia::append(output, buffers, Element{32, 0, false, 0}, color, {}, {3, 1}) ==
            Result::unsupported && same(output, full), "slot bounds");

    output.clear();
    require(append({3, RWGPU_MAX_VERTICES / 3}) == Result::complete && output.size() == RWGPU_MAX_VERTICES,
            "exact C08 output bound");
    const auto filled = output;
    require(append({3, 1}) == Result::too_large && same(output, filled), "existing batch participates in output bound");
}
}

int main() {
    try {
        exercise();
        std::puts("PRIME_VERTEX_ASSEMBLY_PASS indexed=16,32 instances=step0,1,2 atomic_rejection=1");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
