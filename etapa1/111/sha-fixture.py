"""Construct the existing test input from an independently hash-pinned Microsoft PE."""
import hashlib
from pathlib import Path
import struct
import sys

source = Path(sys.argv[1]).read_bytes()
assert hashlib.sha256(source).hexdigest() == '1f30a819be1fbc39d302645ae3280b3488d89cfd83e9ad3f47efb0110d1cd7af'
offset = 0x5f88
body = bytearray(source[offset:offset + 804])
for at in (16, 25, 50, 59):
    struct.pack_into('<i', body, at, 0x95e2c - at - 4)
constant_operands = (67, 122, 149, 176, 203, 242, 291, 341, 401, 465, 510, 551, 602, 651, 708, 761)
for row, at in enumerate(constant_operands):
    struct.pack_into('<i', body, at, 0x8e4cc + 16 * row - at - 4)
assert hashlib.sha256(body).hexdigest() == '61821c75effb01bc629ac4bbb4955b4dde95fdc276a3a64cafb7d50bdbbb451b'
# The differential's reader expects the original canonical winload file offsets.
with Path(sys.argv[2]).open('wb') as fixture:
    for dest, value in ((0x103b34, body), (0x18e200, source[0x2f300:0x2f400]), (0x195b60, source[0x31020:0x31030])):
        fixture.seek(dest)
        fixture.write(value)
