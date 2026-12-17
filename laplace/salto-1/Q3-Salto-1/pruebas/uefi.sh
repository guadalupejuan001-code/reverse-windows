#!/usr/bin/env bash
# Linux x86-64, g++ 14, OpenSSL, zlib. Sin Git ni cambios en Prime.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "${SALTO_ROOT:-$here/..}" && pwd)
cd "$root/Prime"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mx=deps/mundo-X
cxx=${CXX:-g++}
common=(-std=c++17 -O1 -DNDEBUG -frounding-math -Wno-psabi -pthread
  -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=256
  -Itests -Isrc -I"$mx/pc-android/native" -I"$mx/native/include"
  -Ideps/Virtual-qSSD-/include -Ideps/GPU-VIRTUAL/include -Ideps/REVERSE-PC/src)
# Reutiliza las transformaciones y comprobaciones SHA-256 de Prime. Aquí se
# fijan por contenido también los ficheros de integración que el preparador
# habitual coteja contra un checkout. Solo se escribe en el directorio temporal.
python3 -B - "$tmp/compat" <<'PY'
import sys
from pathlib import Path
from hashlib import sha256
from scripts import prepare_quantum_ram_compat as q
pc=Path("deps/REVERSE-PC")
digest=sha256()
for f in sorted([pc/"src/adaptive_reduced.hpp",*(pc/"src/integration").rglob("*")]):
    if f.is_file():
        digest.update(f.relative_to(pc).as_posix().encode()+b"\0"+sha256(f.read_bytes()).digest())
if digest.hexdigest()!="451b8c4f889af70c7c8bba9359c39631a9540451048b6cecd41764e17e1a5013":
    raise SystemExit("Fuentes de integración de REVERSE-PC distintas a las de esta prueba")
src=Path("deps/mundo-X/native/include/mundo_x")
q.checked_bytes(src/"infinite_joint_register.hpp",
                "0e59a905999f576eeeaeb2a51276d3993776ad46b1ecbef7d909c764142c386f")
replacements=q.patches(pc)
out=Path(sys.argv[1])/"mundo_x"
out.mkdir(parents=True)
for name,dig in q.EXPECTED.items():
    content=q.checked_bytes(src/name,dig).decode()
    for old,new in replacements[name]:
        if content.count(old)!=1: raise SystemExit("Cambio ambiguo en "+name)
        content=content.replace(old,new)
    (out/name).write_text('#ifndef REVERSE_WINDOWS_PRIVATE_QUANTUM_RAM\n#error "Private QRAM header"\n#endif\n'+content)
PY
"$cxx" -I"$tmp/compat" "${common[@]}" -c src/quantum_ram_authority.cpp -o "$tmp/qram.o"
"$cxx" "${common[@]}" -DREVERSE_WINDOWS_QRAM_PACKED=1 -DMUNDO_X_PC_ETHER_NEXT=1 \
    "$here/uefi.cpp" qram-lab/src/qram_prime_probe.cpp qram-lab/src/qram_prime_window.cpp \
    "$mx/native/src/ether_transform.cpp" "$mx/native/src/ether_neon.cpp" \
    "$tmp/qram.o" -lcrypto -ldl -lz -o "$tmp/uefi"
"$tmp/uefi" "$root/medios/Invitado-Prime-0.1.iso"
