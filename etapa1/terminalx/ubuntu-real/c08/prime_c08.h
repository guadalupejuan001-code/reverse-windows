/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef PRIME_C08_IOCTL_H
#define PRIME_C08_IOCTL_H
#include <linux/types.h>
#include <linux/ioctl.h>
#define PRIME_C08_API 1u
#define PRIME_C08_MAX_VERTICES 12288u
#define PRIME_C08_MAX_WIDTH 1920u
#define PRIME_C08_MAX_HEIGHT 1080u
/* Clip x,y,z,w with 0 <= z <= w (IEEE754 binary32), then r,g,b,a. No physical addresses. */
struct prime_vertex { __u32 xyzw[4], rgba; };
struct prime_info {
    __u32 api, caps, max_vertices, max_width, max_height, mode_width, mode_height, reserved;
    __aligned_u64 vram, draws, register_writes, errors;
};
/* BGRA top-down, tightly packed. One synchronous call per triangle list. */
struct prime_draw {
    __aligned_u64 vertices, pixels;
    __u32 count, width, height, clear_rgba, capacity, flags, ticket, writes;
};
#define PRIME_C08_INFO _IOR('X', 0x30, struct prime_info)
#define PRIME_C08_DRAW _IOWR('X', 0x31, struct prime_draw)
#endif
