#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
g++ -std=c++17 -O2 -m64 -march=x86-64 -mno-sse -mno-mmx -mno-red-zone \
    -ffreestanding -fno-stack-protector -fno-pie -fno-exceptions -fno-rtti \
    -I../../deps/mundo-X/pc-android/native -c verify.cpp -o "$tmp/verifier.o"
gcc -m64 -c row.S -o "$tmp/row.o"
ld -T guest.ld -o "$tmp/guest" "$tmp/row.o" "$tmp/verifier.o"
objcopy -O binary -j .image "$tmp/guest" "$tmp/image"
python3 - "$tmp/image" "${1:-../../src/rsa_probe/guest_image.inc}" <<'PY'
from pathlib import Path
import sys
data = Path(sys.argv[1]).read_bytes()
assert len(data) < 0x10000
Path(sys.argv[2]).write_text(''.join('    ' + ','.join(f'0x{x:02x}' for x in data[i:i+16]) + ',\n' for i in range(0, len(data), 16)))
PY
