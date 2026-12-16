"""24 cases (8 XPRESS and 8 LZX of 8 KiB, 8 LZMS of 32 KiB), compressed by wimlib. Layout:
u32 count, then per case: u32 format, u32 out_len, u32 in_len, out bytes, in bytes."""
import ctypes, struct, random
w = ctypes.CDLL('libwim.so.15')
def comp(ctype, data):
    c = ctypes.c_void_p()
    assert w.wimlib_create_compressor(ctype, max(len(data), 32768), 50, ctypes.byref(c)) == 0
    out = ctypes.create_string_buffer(len(data))
    n = w.wimlib_compress(data, len(data), out, len(data) - 1, c)
    w.wimlib_free_compressor(c)
    assert n, 'incompressible'
    return out.raw[:n]
random.seed(11)
blob = open('/bin/bash', 'rb').read()
cases = []
for fmt in (1, 2, 3):
    for i in range(8):
        start = 30000 + i * 37000 + fmt * 1111
        size = 32768 if fmt == 3 else 8192  # LZMS: larger chunks, as in ESD files
        d = blob[start:start + size]
        cases.append((fmt, d, comp(fmt, d)))
with open('casos.bin', 'wb') as f:
    f.write(struct.pack('<I', len(cases)))
    for fmt, d, c in cases:
        f.write(struct.pack('<III', fmt, len(d), len(c)) + d + c)
print(sum(len(c) for _, _, c in cases), 'bytes comprimidos')
