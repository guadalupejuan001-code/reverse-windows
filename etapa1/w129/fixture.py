"""Create a test-only Win64 fixture in a throwaway source tree.

No Windows binary is copied. Only the code fingerprints differ in
this copy. Guest CPU, memory, media checks and decoder are unchanged.
"""
from pathlib import Path
import sys

directory = Path(sys.argv[1])
code = directory / "x86_laplace_wim.inc"
# Copy the independent reference in r10 to rdx and return success.
fn = bytes.fromhex("fc 56 57 48 89 d7 4c 89 d6 44 89 c1 c1 e9 03 f3 48 a5 44 89 c1 83 e1 07 f3 a4 5f 5e 31 c0 c3").ljust(1024, b"\x90")
def call(delta):
    return b"\x90"*27 + b"\xe8" + delta.to_bytes(4, "little") + b"\x90"*32

def tag(buf):
    h = 1469598103934665603
    for x in buf:
        h = ((h ^ x) * 1099511628211) & 0xffffffffffffffff
    return f"0x{h:016x}ULL"

s = code.read_text()
for old, blob in [("c3f1953e1ad76cce",fn[:64]),("e6f2d6f1148c4a98",fn[:256]),
                  ("6e1483b2f02d4102",fn),("ef1d4a5c551ad92f",call(0x8cc)),
                  ("724d87748cd2fc50",call(0xf2))]:
    key = "0x"+old+"ULL"
    assert s.count(key)==1
    s = s.replace(key,tag(blob))
code.write_text(s)
(directory/"wim-guest.bin").write_bytes(fn + call(0x8cc) + call(0xf2))
