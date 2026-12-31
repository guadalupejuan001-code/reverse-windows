#!/usr/bin/env bash
# Ajustes de la v18 sobre el sistema de la v17. $1: la raíz del sistema; $2: Prime/src/puente/mundox_dx ya construido (construir-todo.sh).
# DirectX de los juegos de Windows de 32 bits y DirectX 10 (en 32 y en 64): las DLL nuevas y reverse-directx, que ahora también las pone en syswow64.
set -euo pipefail
R=$1; W=$2/wine; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; M=$R/usr/share/reverse/mundox-dx
# Primero se escribe el nuevo y luego toma el nombre: nada de lo demás cambia de sitio.
pon() { cp --preserve=mode,ownership "$2" "$2.v18" 2>/dev/null || : > "$2.v18"; cat "$1" > "$2.v18"; mv -f "$2.v18" "$2"; }
[ -d "$M" ]; mkdir -p "$M/32"; chmod 755 "$M/32"
for f in d3d9 d3d10core d3d11 d3d12 dxgi; do pon "$W/$f.dll" "$M/$f.dll"; done
for f in d3d9 d3d10core d3d11 dxgi; do pon "$W/32/$f.dll" "$M/32/$f.dll"; chmod 644 "$M/32/$f.dll"; done
echo "cartero Mundo X v18 (64 y 32 bits) $(cat "$M"/*.dll "$M"/32/*.dll | sha256sum | cut -c1-12)" > "$T/origen"
pon "$T/origen" "$M/ORIGEN.txt"
chown -R 0:0 "$M"
python3 -I - "$R/usr/local/bin/reverse-directx" "$T/rd" <<'P'
import sys
s = open(sys.argv[1]).read()
if 'syswow64' not in s:
    def cambia(a, b):
        global s
        assert s.count(a) == 1, 'reverse-directx cambió: revisar a mano: ' + a
        s = s.replace(a, b)
    a = '    install -m644 "$mx"/{d3d9,d3d11,d3d12,dxgi}.dll "$sys32/"\n'
    cambia(a, '''    install -m644 "$mx"/{d3d9,d3d10core,d3d11,d3d12,dxgi}.dll "$sys32/"
    # juegos de 32 bits: las mismas piezas, en su carpeta (los de DirectX 12 son de 64)
    wow="$WINEPREFIX/drive_c/windows/syswow64"
    [ ! -d "$wow" ] || install -m644 "$mx"/32/{d3d9,d3d10core,d3d11,dxgi}.dll "$wow/"
''')
    # DirectX 10 ya va por el cartero: Wine pone d3d10.dll y d3d10_1.dll, y su d3d10core es el nuestro
    cambia('    for d in d3d9 d3d11 d3d12 dxgi; do', '    for d in d3d9 d3d10core d3d11 d3d12 dxgi; do')
open(sys.argv[2], 'w').write(s)
P
pon "$T/rd" "$R/usr/local/bin/reverse-directx"
