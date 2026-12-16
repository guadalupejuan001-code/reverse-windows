#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Portable core shared by the display-only miniport and its host test.
 * Pixels are top-down BGRX32. A shadow surface makes overlapping moves exact
 * without reading the uncached PCI framebuffer. Each move is completed before
 * the next, and all moves precede dirty rectangles (the WDDM contract).
 */
typedef struct PrimeDisplayRect { int32_t left, top, right, bottom; } PrimeDisplayRect;
typedef struct PrimeDisplayMove { int32_t x, y; PrimeDisplayRect destination; } PrimeDisplayMove;
typedef struct PrimeDisplaySurface {
    uint8_t* pixels;
    uint32_t width, height, pitch;
    size_t bytes;
} PrimeDisplaySurface;
typedef void (*PrimeDisplayWriteRow)(void* context, uint32_t x, uint32_t y,
                                     const uint8_t* pixels, uint32_t bytes);

static inline int prime_display_surface_valid(const PrimeDisplaySurface* s) {
    return s && s->pixels && s->width && s->height && s->width <= INT32_MAX &&
        s->height <= INT32_MAX && s->width <= UINT32_MAX / 4 && s->pitch >= s->width * 4 &&
        (uint64_t)s->pitch * s->height <= s->bytes;
}
static inline int prime_display_rect_valid(const PrimeDisplaySurface* s, const PrimeDisplayRect* r) {
    return r && r->left >= 0 && r->top >= 0 && r->right >= r->left && r->bottom >= r->top &&
        (uint32_t)r->right <= s->width && (uint32_t)r->bottom <= s->height;
}
static inline int prime_display_move_valid(const PrimeDisplaySurface* s, const PrimeDisplayMove* m) {
    return m && prime_display_rect_valid(s, &m->destination) && m->x >= 0 && m->y >= 0 &&
        (uint64_t)(uint32_t)m->x + (uint32_t)(m->destination.right - m->destination.left) <= s->width &&
        (uint64_t)(uint32_t)m->y + (uint32_t)(m->destination.bottom - m->destination.top) <= s->height;
}
static inline void prime_display_flush_rect(const PrimeDisplaySurface* s, const PrimeDisplayRect* r,
                                           PrimeDisplayWriteRow write_row, void* context) {
    const uint32_t bytes = (uint32_t)(r->right - r->left) * 4;
    if (!bytes) return;
    for (int32_t y = r->top; y < r->bottom; ++y)
        write_row(context, (uint32_t)r->left, (uint32_t)y,
            s->pixels + (size_t)y * s->pitch + (size_t)r->left * 4, bytes);
}
static inline void prime_display_move(PrimeDisplaySurface* s, const PrimeDisplayMove* m) {
    const PrimeDisplayRect* r = &m->destination;
    const uint32_t rows = (uint32_t)(r->bottom - r->top), bytes = (uint32_t)(r->right - r->left) * 4;
    if (!bytes || !rows) return;
    /* Vertical ordering plus memmove for each row handles all overlap cases. */
    const int bottom_up = r->top > m->y;
    for (uint32_t row = 0; row < rows; ++row) {
        const uint32_t y = bottom_up ? rows - row - 1 : row;
        memmove(s->pixels + (size_t)(r->top + y) * s->pitch + (size_t)r->left * 4,
                s->pixels + (size_t)(m->y + y) * s->pitch + (size_t)m->x * 4, bytes);
    }
}
static inline void prime_display_copy(PrimeDisplaySurface* s, const uint8_t* source, uint32_t pitch,
                                     const PrimeDisplayRect* r) {
    const uint32_t bytes = (uint32_t)(r->right - r->left) * 4;
    if (!bytes) return;
    for (int32_t y = r->top; y < r->bottom; ++y)
        memcpy(s->pixels + (size_t)y * s->pitch + (size_t)r->left * 4,
               source + (size_t)y * pitch + (size_t)r->left * 4, bytes);
}

/* Validate every rectangle before mutating the shadow or touching MMIO.
 * Source bytes describe the accessible complete source surface. This function
 * never retains a source pointer and reports synchronous completion only.
 */
static inline int prime_display_present(PrimeDisplaySurface* s, const uint8_t* source,
        uint32_t source_pitch, size_t source_bytes, const PrimeDisplayMove* moves, size_t move_count,
        const PrimeDisplayRect* dirty, size_t dirty_count, int full_frame,
        PrimeDisplayWriteRow write_row, void* context) {
    if (!prime_display_surface_valid(s) || !write_row || (move_count && !moves) || (dirty_count && !dirty))
        return 0;
    if ((full_frame || dirty_count) && (!source || source_pitch < s->width * 4 ||
        (uint64_t)source_pitch * s->height > source_bytes)) return 0;
    for (size_t i = 0; i < move_count; ++i) if (!prime_display_move_valid(s, moves + i)) return 0;
    for (size_t i = 0; i < dirty_count; ++i) if (!prime_display_rect_valid(s, dirty + i)) return 0;
    if (full_frame) {
        const PrimeDisplayRect all = {0, 0, (int32_t)s->width, (int32_t)s->height};
        prime_display_copy(s, source, source_pitch, &all);
        prime_display_flush_rect(s, &all, write_row, context);
        return 1;
    }
    for (size_t i = 0; i < move_count; ++i) {
        prime_display_move(s, moves + i);
        prime_display_flush_rect(s, &moves[i].destination, write_row, context);
    }
    for (size_t i = 0; i < dirty_count; ++i) {
        prime_display_copy(s, source, source_pitch, dirty + i);
        prime_display_flush_rect(s, dirty + i, write_row, context);
    }
    return 1;
}
