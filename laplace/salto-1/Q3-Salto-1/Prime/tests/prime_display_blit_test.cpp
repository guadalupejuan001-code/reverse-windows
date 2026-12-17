#include "../guest/windows/prime_display_blit.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

namespace {
void require(bool ok, const char* expression) {
    if (!ok) { std::cerr << "CHECK failed: " << expression << "\n"; std::abort(); }
}
#define CHECK(expression) require(!!(expression), #expression)
constexpr unsigned width = 13, height = 11, pitch = width * 4 + 12;
constexpr unsigned source_pitch = width * 4 + 20;
struct Screen {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(pitch * height, 0xab);
    uint64_t writes = 0, write_bytes = 0;
};
void output(void* p, uint32_t x, uint32_t y, const uint8_t* data, uint32_t bytes) {
    auto& screen = *static_cast<Screen*>(p);
    CHECK(x <= width && y < height && bytes <= (width - x) * 4);
    std::memcpy(screen.bytes.data() + y * pitch + x * 4, data, bytes);
    ++screen.writes;
    screen.write_bytes += bytes;
}
void reference_move(std::vector<uint8_t>& pixels, const PrimeDisplayMove& move) {
    const auto before = pixels;
    for (int y = move.destination.top; y < move.destination.bottom; ++y)
        for (int x = move.destination.left; x < move.destination.right; ++x)
            for (int b = 0; b < 4; ++b)
                pixels[y * pitch + x * 4 + b] = before[(move.y + y - move.destination.top) * pitch +
                    (move.x + x - move.destination.left) * 4 + b];
}
void reference_dirty(std::vector<uint8_t>& pixels, const std::vector<uint8_t>& source,
                     const PrimeDisplayRect& rect) {
    for (int y = rect.top; y < rect.bottom; ++y)
        for (int x = rect.left; x < rect.right; ++x)
            for (int b = 0; b < 4; ++b)
                pixels[y * pitch + x * 4 + b] = source[y * source_pitch + x * 4 + b];
}
void check(const std::vector<uint8_t>& shadow, const Screen& screen, const std::vector<uint8_t>& expected) {
    CHECK(shadow == expected);
    CHECK(screen.bytes == expected); // Includes canary padding at every row.
}
}
int main() {
    std::mt19937 rng(0xC083u);
    std::vector<uint8_t> shadow(pitch * height, 0xab), expected = shadow;
    std::vector<uint8_t> source(source_pitch * height);
    for (auto& b : source) b = static_cast<uint8_t>(rng());
    PrimeDisplaySurface surface{shadow.data(), width, height, pitch, shadow.size()};
    Screen screen;
    const PrimeDisplayRect all{0, 0, width, height};
    CHECK(prime_display_present(&surface, source.data(), source_pitch, source.size(),
        nullptr, 0, nullptr, 0, 1, output, &screen));
    reference_dirty(expected, source, all);
    check(shadow, screen, expected);
    CHECK(screen.write_bytes == width * height * 4);

    // Horizontal, vertical and diagonal overlap in both directions; unlike
    // the implementation, the oracle snapshots the entire source per move.
    const std::array<PrimeDisplayMove, 8> overlap{{
        {0, 0, {1, 0, 13, 11}}, {1, 0, {0, 0, 12, 11}},
        {0, 0, {0, 1, 13, 11}}, {0, 1, {0, 0, 13, 10}},
        {0, 0, {1, 1, 13, 11}}, {1, 1, {0, 0, 12, 10}},
        {1, 0, {0, 1, 12, 11}}, {0, 1, {1, 0, 13, 10}}
    }};
    for (const auto& move : overlap) {
        CHECK(prime_display_present(&surface, nullptr, 0, 0, &move, 1, nullptr, 0, 0, output, &screen));
        reference_move(expected, move);
        check(shadow, screen, expected);
    }
    // Sequential moves can depend on preceding moves; dirty pixels win last.
    for (unsigned iteration = 0; iteration != 1200; ++iteration) {
        for (auto& b : source) b = static_cast<uint8_t>(rng());
        std::vector<PrimeDisplayMove> moves(1 + rng() % 8);
        std::vector<PrimeDisplayRect> dirty(1 + rng() % 8);
        for (auto& m : moves) {
            const int w = 1 + rng() % width, h = 1 + rng() % height;
            m.x = rng() % (width - w + 1); m.y = rng() % (height - h + 1);
            const int x = rng() % (width - w + 1), y = rng() % (height - h + 1);
            m.destination = {x, y, x + w, y + h};
            reference_move(expected, m);
        }
        for (auto& r : dirty) {
            const int x = rng() % width, y = rng() % height;
            r = {x, y, x + 1 + static_cast<int>(rng() % (width - x)),
                         y + 1 + static_cast<int>(rng() % (height - y))};
            reference_dirty(expected, source, r);
        }
        CHECK(prime_display_present(&surface, source.data(), source_pitch, source.size(),
            moves.data(), moves.size(), dirty.data(), dirty.size(), 0, output, &screen));
        check(shadow, screen, expected);
    }
    // Entire call must reject before applying the first valid move or dirty.
    const auto before = shadow;
    const auto writes_before = screen.writes;
    const std::array<PrimeDisplayRect, 6> bad{{{-1,0,1,1},{0,-1,1,1},{2,0,1,1},
        {0,2,1,1},{0,0,width+1,1},{0,0,1,height+1}}};
    for (const auto& r : bad) {
        const PrimeDisplayRect rects[] = {{0,0,2,2}, r};
        CHECK(!prime_display_present(&surface, source.data(), source_pitch, source.size(),
            overlap.data(), 1, rects, 2, 0, output, &screen));
        CHECK(shadow == before && screen.writes == writes_before);
    }
    PrimeDisplayMove invalid[] = {{0,0,{0,0,2,2}}, {INT32_MAX,0,{0,0,2,2}}};
    CHECK(!prime_display_present(&surface, source.data(), source_pitch, source.size(), invalid, 2,
        &all, 1, 0, output, &screen));
    CHECK(shadow == before && screen.writes == writes_before);
    CHECK(!prime_display_present(&surface, source.data(), source_pitch, source.size()-1,
        nullptr, 0, &all, 1, 0, output, &screen));
    CHECK(!prime_display_present(&surface, source.data(), width * 4 - 1, source.size(),
        nullptr, 0, &all, 1, 0, output, &screen));
    CHECK(!prime_display_present(&surface, nullptr, source_pitch, source.size(),
        nullptr, 0, nullptr, 0, 1, output, &screen));
    PrimeDisplaySurface huge{shadow.data(), UINT32_MAX, height, pitch, shadow.size()};
    CHECK(!prime_display_surface_valid(&huge));
    huge = surface; huge.bytes = shadow.size() - 1;
    CHECK(!prime_display_surface_valid(&huge));
    const PrimeDisplayRect empty{0,0,0,0};
    CHECK(prime_display_present(&surface, source.data(), source_pitch, source.size(),
        nullptr, 0, &empty, 1, 0, output, &screen));
    CHECK(shadow == before && screen.writes == writes_before);
    std::cout << "PRIME_DISPLAY_BLIT_PASS full_frame=1 overlap_directions=8 random_frames=1200 bounds_atomic=1 padding=1\n";
}
