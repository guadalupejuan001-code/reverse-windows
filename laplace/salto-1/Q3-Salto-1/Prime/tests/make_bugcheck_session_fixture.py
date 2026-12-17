#!/usr/bin/env python3
"""Create a synthetic AMD64 EFI/ISO fixture. Contains no Windows code.

The guest exits boot services, installs its own page tables, and sets LSTAR.
A synthetic in-memory PE identity describes known test bytes at the requested
RVAs. This validates plumbing only; it is not a Windows boot.
"""
import argparse
import json
import struct
from pathlib import Path


def put(data, offset, value, width):
    data[offset:offset + width] = value.to_bytes(width, 'little')


def make(base, bugcode, valid_identity):
    image_base, kernel_phys = 0x1000000, 0x1200000
    text = bytearray(0x10000)
    code = bytearray()
    fail_branches = []

    def emit(*values):
        code.extend(values)

    def immediate(value, width):
        code.extend(value.to_bytes(width, 'little'))

    def mov(reg, value):
        emit(0x48 if reg < 8 else 0x49, 0xb8 + (reg & 7))
        immediate(value, 8)

    def check():
        emit(0x48, 0x85, 0xc0, 0x0f, 0x85)
        fail_branches.append(len(code))
        immediate(0, 4)

    emit(0xfa, 0xfc, 0x49, 0x89, 0xcd, 0x4c, 0x8b, 0x62, 0x60)  # CLI; save handle; boot services.
    map_buffer, key, size, descriptor_size, version = (0x100d000, 0x100eff0, 0x100eff8, 0x100efe0, 0x100efe8)
    # GetMemoryMap(size, buffer, key, descriptor_size, version).
    for reg, value in [(1, size), (2, map_buffer), (8, key), (9, descriptor_size), (3, version)]:
        mov(reg, value)
    emit(0x49, 0x8b, 0x84, 0x24)
    immediate(24 + 4 * 8, 4)
    emit(0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0x5c, 0x24, 0x20, 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x28)
    check()
    # ExitBootServices(saved handle, current key).
    emit(0x4c, 0x89, 0xe9)
    mov(3, key)
    emit(0x48, 0x8b, 0x13, 0x49, 0x8b, 0x84, 0x24)
    immediate(24 + 26 * 8, 4)
    emit(0x48, 0x83, 0xec, 0x28, 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x28)
    check()
    mov(0, 0x1008000)
    emit(0x0f, 0x22, 0xd8)  # MOV CR3,RAX.
    mov(1, 0xc0000082)
    mov(0, (base + 0x40f000) & 0xffffffff)
    mov(2, (base + 0x40f000) >> 32)
    emit(0x0f, 0x30)  # WRMSR LSTAR.
    mov(0, 0x4255474341505455)
    emit(0xf4)
    failed = len(code)
    mov(0, 0x4641494c43415054)
    emit(0xf4)
    for at in fail_branches:
        put(code, at, failed - (at + 4), 4)
    text[:len(code)] = code
    # .text starts at VA 0x1001000. All structures below use that translation.
    for address, value in [(size, 4096), (0x1008000, 0x1009003),
                           (0x1009000, 0x100a003),
                           (0x1008000 + ((base >> 39) & 511) * 8, 0x100b003),
                           (0x100b000 + ((base >> 30) & 511) * 8, 0x100c003)]:
        put(text, address - (image_base + 0x1000), value, 8)
    for i in range(512):
        put(text, 0x100a000 - (image_base + 0x1000) + i * 8, i * 0x200000 | 0x83, 8)
    for i in range(9):
        put(text, 0x100c000 - (image_base + 0x1000) + (((base >> 21) & 511) + i) * 8,
            (kernel_phys + i * 0x200000) | 0x83, 8)

    kernel = bytearray(0xc4c000)
    put(kernel, 0, 0x5a4d, 2)
    put(kernel, 0x3c, 0x110, 4)
    nt, opt = 0x110, 0x128
    for offset, value, width in [(nt, 0x4550, 4), (nt + 4, 0x8664, 2), (nt + 6, 1, 2),
                                 (nt + 8, 0xf71f414a, 4), (nt + 20, 240, 2), (opt, 0x20b, 2),
                                 (opt + 56, 0x1046000, 4), (opt + 60, 0x1000, 4),
                                 (opt + 64, 0xa6a325, 4), (opt + 108, 16, 4),
                                 (opt + 112 + 48, 0x10970, 4), (opt + 112 + 52, 28, 4),
                                 (0x10970 + 12, 2, 4), (0x10970 + 16, 37, 4),
                                 (0x10970 + 20, 0x40730, 4), (0x40730 + 20, 1, 4)]:
        put(kernel, offset, value, width)
    kernel[0x40730:0x40734] = b'RSDS'
    kernel[0x40734:0x40744] = bytes.fromhex('0c4d2889aca627c84b9a44bd5af9290b')
    if not valid_identity:
        kernel[0x40734] ^= 1
    kernel[0x40748:0x40755] = b'ntkrnlmp.pdb\0'
    globals_ = [bugcode, 0x123456789abcdef0, 0xfffff80447123456, 0, 0xfedcba9876543210]
    for i, value in enumerate(globals_):
        put(kernel, 0xc2b340 + i * 8, value, 8)
    put(kernel, 0xc4ae3c, 0x1234abcd, 4)

    pe = bytearray(0x200 + len(text) + len(kernel))
    put(pe, 0, 0x5a4d, 2)
    put(pe, 0x3c, 0x80, 4)
    nt, opt, section = 0x80, 0x98, 0x188
    for offset, value, width in [(nt, 0x4550, 4), (nt + 4, 0x8664, 2), (nt + 6, 2, 2),
                                 (nt + 20, 240, 2), (opt, 0x20b, 2), (opt + 16, 0x1000, 4),
                                 (opt + 24, image_base, 8), (opt + 32, 0x1000, 4),
                                 (opt + 36, 512, 4), (opt + 56, 0x1246000, 4),
                                 (opt + 60, 512, 4), (opt + 68, 10, 2)]:
        put(pe, offset, value, width)
    for at, name, va, virtual, raw, raw_size, flags in [
            (section, b'.text', 0x1000, len(text), 0x200, len(text), 0xe0000020),
            (section + 40, b'.kernel', 0x200000, 0x1046000, 0x200 + len(text), len(kernel), 0xc0000040)]:
        pe[at:at + len(name)] = name
        for offset, value in [(8, virtual), (12, va), (16, raw_size), (20, raw), (36, flags)]:
            put(pe, at + offset, value, 4)
    pe[0x200:0x200 + len(text)] = text
    pe[0x200 + len(text):] = kernel

    block, first = 2048, 32
    blocks = first + (len(pe) + block - 1) // block
    iso = bytearray(blocks * block)
    for n in (16, 17, 18):
        iso[n * block + 1:n * block + 6] = b'CD001'
        iso[n * block + 6] = 1
    iso[16 * block], iso[18 * block] = 1, 255
    iso[17 * block + 7:17 * block + 30] = b'EL TORITO SPECIFICATION'
    put(iso, 17 * block + 0x47, 19, 4)
    catalog = 19 * block
    iso[catalog], iso[catalog + 1], iso[catalog + 30], iso[catalog + 31] = 1, 0xef, 0x55, 0xaa
    checksum = sum(int.from_bytes(iso[i:i + 2], 'little') for i in range(catalog, catalog + 32, 2))
    put(iso, catalog + 28, (-checksum) & 0xffff, 2)
    iso[catalog + 32] = 0x88
    put(iso, catalog + 38, 4, 2)
    put(iso, catalog + 40, 24, 4)
    # The fixture's loader is read from the ISO tree. A bounded empty FAT ESP
    # supplies the installer medium's existing GPT/El Torito plumbing.
    fat = 24 * block
    for offset, value, width in [(11, 512, 2), (13, 1, 1), (14, 1, 2), (16, 1, 1),
                                 (17, 16, 2), (19, 4, 2), (21, 0xf8, 1), (22, 1, 2),
                                 (510, 0xaa55, 2), (512, 0xfffff8, 3)]:
        put(iso, fat + offset, value, width)

    def both(at, value, width):
        put(iso, at, value, width)
        iso[at + width:at + width * 2] = value.to_bytes(width, 'big')

    def record(at, start, count, directory, name):
        length = (33 + len(name) + 1) & ~1
        iso[at] = length
        both(at + 2, start, 4)
        both(at + 10, count, 4)
        iso[at + 25] = 2 if directory else 0
        both(at + 28, 1, 2)
        iso[at + 32] = len(name)
        iso[at + 33:at + 33 + len(name)] = name
        return length

    for off, value, width in [(80, blocks, 4), (120, 1, 2), (124, 1, 2), (128, block, 2)]:
        both(16 * block + off, value, width)
    record(16 * block + 156, 20, block, True, b'\0')
    for directory in range(20, 23):
        at = directory * block
        at += record(at, directory, block, True, b'\0')
        at += record(at, max(20, directory - 1), block, True, b'\1')
        if directory < 22:
            record(at, directory + 1, block, True, b'EFI' if directory == 20 else b'BOOT')
        else:
            record(at, first, len(pe), False, b'BOOTX64.EFI;1')
    iso[first * block:first * block + len(pe)] = pe
    return iso


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    cases = [('reference', 0xfffff80446400000, 0x139, True),
             ('relocated', 0xfffff8021ac00000, 0, True),
             ('wrong_identity', 0xfffff80446400000, 0x139, False)]
    for name, base, bugcode, valid in cases:
        (args.directory / (name + '.iso')).write_bytes(make(base, bugcode, valid))
    print(json.dumps({'synthetic_guest': True, 'windows_code_included': False, 'cases': len(cases)}))
