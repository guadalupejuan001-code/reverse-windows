#pragma once
#include "prime_display_blit.h"
#include "../../src/c08_present_dma.h"

// Portable dirty-row collection for synchronous PRESENT_RAM. Adjacent rows
// with the same interval become one rectangle. An exceptionally fragmented
// frame falls back to a bounding rectangle of the final shadow, so metadata
// remains bounded while the image stays exact.
typedef struct PrimeDisplayDamage {
    uint32_t left[RWGPU_MAX_HEIGHT], right[RWGPU_MAX_HEIGHT];
} PrimeDisplayDamage;

static inline void prime_display_damage_reset(PrimeDisplayDamage* damage) {
    memset(damage, 0, sizeof(*damage));
}
static inline void prime_display_damage_row(void* context, uint32_t x, uint32_t y,
        const uint8_t* pixels, uint32_t bytes) {
    PrimeDisplayDamage* damage = (PrimeDisplayDamage*)context;
    (void)pixels;
    if (!bytes || y >= RWGPU_MAX_HEIGHT) return;
    const uint32_t right = x + bytes / 4;
    if (!damage->right[y] || x < damage->left[y]) damage->left[y] = x;
    if (right > damage->right[y]) damage->right[y] = right;
}
static inline uint32_t prime_display_damage_rectangles(const PrimeDisplayDamage* damage,
        uint32_t height, RwGpuPresentRect* rectangles, uint32_t capacity) {
    uint32_t count = 0, first_y = height, last_y = 0, min_x = UINT32_MAX, max_x = 0;
    if (!rectangles || !capacity || height > RWGPU_MAX_HEIGHT) return 0;
    for (uint32_t y = 0; y < height; ++y) {
        if (!damage->right[y]) continue;
        const uint32_t left = damage->left[y], right = damage->right[y];
        if (first_y == height) first_y = y;
        last_y = y + 1;
        if (left < min_x) min_x = left;
        if (right > max_x) max_x = right;
        if (count && count <= capacity && rectangles[count - 1].x == left &&
            rectangles[count - 1].width == right - left &&
            rectangles[count - 1].y + rectangles[count - 1].height == y) {
            ++rectangles[count - 1].height;
        } else {
            if (count < capacity) rectangles[count] = (RwGpuPresentRect){left, y, right - left, 1};
            ++count;
        }
    }
    if (count > capacity) {
        rectangles[0] = (RwGpuPresentRect){min_x, first_y, max_x - min_x, last_y - first_y};
        count = 1;
    }
    return count;
}
