#!/usr/bin/env python3
"""Convert the probe's PPM screenshots to small PNGs (half size), no dependencies."""
import struct, sys, zlib
from pathlib import Path

def png(path_in, path_out, step=2):
    data = Path(path_in).read_bytes()
    parts = data.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    pix = parts[3]
    rows = []
    for y in range(0, h, step):
        row = bytearray(b'\x00')
        base = y * w * 3
        for x in range(0, w, step):
            row += pix[base + 3 * x: base + 3 * x + 3]
        rows.append(bytes(row))
    raw = b''.join(rows)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    out = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', (w + step - 1) // step,
                                                           len(rows), 8, 2, 0, 0, 0))
    out += chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')
    Path(path_out).write_bytes(out)

for f in sys.argv[1:]:
    if Path(f).stat().st_size > 20:
        png(f, str(Path(f).with_suffix('.png')))
