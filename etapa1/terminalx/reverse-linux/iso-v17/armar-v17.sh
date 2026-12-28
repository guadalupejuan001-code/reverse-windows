#!/usr/bin/env bash
# Reverse D Linux v17: la ISO v16 con los ajustes de ajustes-v17.sh. El disco del teléfono cita bytes de la ISO por su sitio;
# por eso aquí NO se rehace el sistema: se abre el que va dentro de la v16 y se cambian solo esos archivos. Lo demás queda
# en el mismo byte, y un disco hecho con la v16 sigue leyendo bien.
set -euo pipefail
V=/home/claude/work/v8; AQUI=$(cd "$(dirname "$0")" && pwd); I=$V/reverse-d-linux-v17.iso
cd "$V"; [ -f "$I" ] || { 7z x -y -o"$V" entrega16/reverse-d-linux-v16-iso.7z.001 > /dev/null; sha256sum -c reverse-d-linux-v16.iso.sha256; mv reverse-d-linux-v16.iso "$I"; }
read -r LBA BYTES < <(xorriso -indev "$I" -find /ubuntu/rootfs.ext4 -exec report_lba 2>/dev/null | grep "File data" | awk -F, 'NR==1{l=$2+0} {b=$4+0} END{print l, b}')
read -r HLBA HBYTES < <(xorriso -indev "$I" -find /ubuntu/rootfs.ext4.sha256 -exec report_lba 2>/dev/null | grep "File data" | awk -F, '{print $2+0, $4+0}')
M=$(mktemp -d)
mount -o loop,offset=$((LBA * 2048)),sizelimit="$BYTES",noatime "$I" "$M"
bash "$AQUI/ajustes-v17.sh" "$M"
umount "$M"; rmdir "$M"
H=$(dd if="$I" bs=4M iflag=skip_bytes,count_bytes skip=$((LBA * 2048)) count="$BYTES" status=none | sha256sum | cut -d' ' -f1)
[ "$HBYTES" = "$(printf '%s  rootfs.ext4\n' "$H" | wc -c)" ]
printf '%s  rootfs.ext4\n' "$H" | dd of="$I" bs=2048 seek="$HLBA" conv=notrunc status=none
echo "sistema $H, bloque $LBA, $BYTES bytes"
sha256sum "$(basename "$I")" > "$I.sha256"; cat "$I.sha256"
