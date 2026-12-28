#!/usr/bin/env bash
# Ajustes de la v17 sobre el sistema de la v16. $1: la raíz del sistema.
# 1. La barra y los avisos ya no miran cada pocos segundos: duermen hasta que algo cambia.
# 2. El escritorio encuentra el sonido aunque la máquina arranque lenta (a systemd se le vence el plazo de 25 s y no avisa dónde está).
set -euo pipefail
R=$1; AQUI=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
# Primero se escribe el nuevo y luego toma el nombre: nada de lo demás cambia de sitio.
pon() { cp --preserve=mode,ownership "$2" "$2.v17" 2>/dev/null || : > "$2.v17"; cat "$1" > "$2.v17"; mv -f "$2.v17" "$2"; }
gcc -O2 -static -s -Wall -o "$T/reverse-espera" "$AQUI/reverse-espera.c"
pon "$T/reverse-espera" "$R/usr/local/bin/reverse-espera"; chown 0:0 "$R/usr/local/bin/reverse-espera"; chmod 755 "$R/usr/local/bin/reverse-espera"
pon "$AQUI/reverse-avisos" "$R/usr/local/bin/reverse-avisos"; pon "$AQUI/reverse-volumen" "$R/usr/local/bin/reverse-volumen"
for d in etc/skel home/x; do
  pon "$AQUI/tint2rc" "$R/$d/.config/tint2/tint2rc"
  grep -q 'v17' "$R/$d/.xinitrc" && continue
  python3 -I - "$R/$d/.xinitrc" "$T/xinitrc" <<'P'
import sys
s = open(sys.argv[1]).read()
a = '# Con sesión de usuario (systemd),'
assert s.count(a) == 1
open(sys.argv[2], 'w').write(s.replace(a, '''# v17: si la máquina arranca lenta, a systemd se le vence el plazo y no dice dónde está la sesión; se espera a que exista.
if [ -z "$XDG_RUNTIME_DIR" ]; then
  aqui=/run/user/$(id -u); n=0
  while [ ! -S "$aqui/bus" ] && [ $n -lt 60 ]; do sleep 1; n=$((n + 1)); done
  [ -S "$aqui/bus" ] && export XDG_RUNTIME_DIR="$aqui"
fi
''' + a))
P
  pon "$T/xinitrc" "$R/$d/.xinitrc"
done
