#!/usr/bin/env bash
# Reverse D Linux v18: la ISO v17 con DirectX de 32 bits y DirectX 10 (ajustes-v18.sh) y el arranque que deja ver los archivos a los programas de
# 32 bits (iso-v15/init, xino=off). Como la v17, se cambia en su sitio: un disco hecho con la v16 o la v17 sigue leyendo bien.
# Antes: Prime/src/puente/mundox_dx/construir-todo.sh. Uso: armar-v18.sh CARPETA_mundox_dx
set -euo pipefail
V=${V:-/home/claude/work/v8}; AQUI=$(cd "$(dirname "$0")" && pwd); DX=$(realpath "$1"); I=$V/reverse-d-linux-v18.iso
cd "$V"; [ -f "$I" ] || cp --reflink=auto reverse-d-linux-v17.iso "$I"
sitio() { xorriso -indev "$I" -find "$1" -exec report_lba 2>/dev/null | grep "File data" | awk -F, 'NR==1{l=$2+0} {b+=$4} END{print l, b}'; }
T=$(mktemp -d)
# 1. El arranque: mismo initrd con el init nuevo. Tiene que caber en los mismos bloques; lo que sobra va en ceros.
read -r ILBA IBYTES < <(sitio /initrd)
dd if="$I" bs=2048 skip="$ILBA" count=$(((IBYTES + 2047) / 2048)) status=none | head -c "$IBYTES" > "$T/initrd"
mkdir "$T/i"; (cd "$T/i" && cpio -idm --quiet < "$T/initrd")
# El init nuevo entra sin su línea de comentario sobre xino=off: con ella el initrd pasaba por 36 bytes del sitio que tiene en la ISO.
grep -v '^# xino=off:' "$AQUI/../iso-v15/init" > "$T/i/init"; chmod 755 "$T/i/init"; grep -q 'xino=off,lowerdir' "$T/i/init"
(cd "$T/i" && find . | LC_ALL=C sort | cpio -o -H newc --quiet --owner 0:0) > "$T/nuevo"
# cpio rellena con ceros hasta un múltiplo de 512: lo que cuenta es hasta dónde llega el último registro (TRAILER!!!).
N=$(python3 -I -c 'import sys; d=open(sys.argv[1],"rb").read(); i=d.rfind(b"TRAILER!!!"); assert i>0; print((i+11+3)//4*4)' "$T/nuevo")
[ "$N" -le "$IBYTES" ] || { echo "el initrd creció ($N > $IBYTES): hay que rehacer la ISO con armar-v16.sh"; exit 1; }
truncate -s "$IBYTES" "$T/nuevo"; dd if="$T/nuevo" of="$I" bs=2048 seek="$ILBA" conv=notrunc status=none
# 2. El sistema
read -r LBA BYTES < <(xorriso -indev "$I" -find /ubuntu/rootfs.ext4 -exec report_lba 2>/dev/null | grep "File data" | awk -F, 'NR==1{l=$2+0} {b=$4+0} END{print l, b}')
read -r HLBA HBYTES < <(sitio /ubuntu/rootfs.ext4.sha256)
mkdir "$T/m"; mount -o loop,offset=$((LBA * 2048)),sizelimit="$BYTES",noatime "$I" "$T/m"
bash "$AQUI/ajustes-v18.sh" "$T/m" "$DX"
bash "$AQUI/optimiza-v18.sh" "$T/m"   # lo que el sistema hacía sin que nadie lo pidiera
umount "$T/m"
H=$(dd if="$I" bs=4M iflag=skip_bytes,count_bytes skip=$((LBA * 2048)) count="$BYTES" status=none | sha256sum | cut -d' ' -f1)
[ "$HBYTES" = "$(printf '%s  rootfs.ext4\n' "$H" | wc -c)" ]
printf '%s  rootfs.ext4\n' "$H" | dd of="$I" bs=2048 seek="$HLBA" conv=notrunc status=none
rm -rf "$T"
echo "sistema $H, bloque $LBA, $BYTES bytes"
sha256sum "$(basename "$I")" > "$I.sha256"; cat "$I.sha256"
