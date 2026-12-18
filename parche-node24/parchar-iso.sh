#!/usr/bin/env bash
# Toma tu ISO ya hecha y saca una ISO nueva con los parches de esta carpeta adentro
# (cada meter-*.sh que haya aquí; en esta rama, Node.js 24).
# El arranque (BIOS/UEFI) se copia tal cual de tu ISO: no se toca.
# Uso (como root):  bash parchar-iso.sh reverse-linux.iso reverse-linux-nueva.iso
# Necesita: xorriso, squashfs-tools e internet (o los paquetes junto a este script).
set -euo pipefail
ENTRA=$(realpath -e "${1:?ISO de entrada}"); SALE=$(realpath -m "${2:?ISO de salida}")
aqui=$(cd "$(dirname "$0")" && pwd)
for h in xorriso mksquashfs unsquashfs; do command -v $h >/dev/null || { echo "Falta $h: apt install xorriso squashfs-tools"; exit 1; }; done
T=$(mktemp -d /var/tmp/parche-iso.XXXX); trap 'rm -rf "$T"' EXIT

echo "🧭 Buscando el sistema dentro de la ISO…"
SQ=$(xorriso -indev "$ENTRA" -find / -name '*.squashfs' 2>/dev/null | tr -d "'" | while read -r p; do
  printf '%s %s\n' "$(xorriso -indev "$ENTRA" -lsl "$p" 2>/dev/null | awk '{print $5}' | tail -1)" "$p"; done | sort -n | tail -1 | cut -d' ' -f2)
[ -n "$SQ" ] || { echo "No encontré ningún .squashfs en la ISO."; exit 1; }
echo "   sistema: $SQ"
xorriso -osirrox on -indev "$ENTRA" -extract "$SQ" "$T/viejo.squashfs" >/dev/null 2>&1
COMP=$(unsquashfs -s "$T/viejo.squashfs" | awk '/^Compression/{print $2}'); COMP=${COMP:-xz}
echo "🧭 Abriendo el sistema ($COMP)…"
unsquashfs -q -d "$T/rootfs" "$T/viejo.squashfs"
rm -f "$T/viejo.squashfs"

parches=("$aqui"/meter-*.sh)
[ -e "${parches[0]}" ] || { echo "No hay ningún meter-*.sh junto a este script."; exit 1; }
for m in "${parches[@]}"; do echo "🧭 Aplicando $(basename "$m")…"; bash "$m" "$T/rootfs"; done

echo "🧭 Cerrando el sistema otra vez…"
mksquashfs "$T/rootfs" "$T/nuevo.squashfs" -comp "$COMP" -noappend -quiet -no-progress
dir=$(dirname "$SQ"); extra=()
if xorriso -indev "$ENTRA" -ls "$dir/filesystem.size" >/dev/null 2>&1; then
  du -sx --block-size=1 "$T/rootfs" | cut -f1 > "$T/filesystem.size"; extra+=(-map "$T/filesystem.size" "$dir/filesystem.size")
fi
if xorriso -indev "$ENTRA" -ls "$dir/filesystem.manifest" >/dev/null 2>&1; then
  chroot "$T/rootfs" dpkg-query -W --showformat='${Package} ${Version}\n' > "$T/filesystem.manifest"; extra+=(-map "$T/filesystem.manifest" "$dir/filesystem.manifest")
fi

echo "🧭 Armando la ISO nueva (arranque copiado de la original)…"
rm -f "$SALE"
xorriso -indev "$ENTRA" -outdev "$SALE" -boot_image any replay \
  -map "$T/nuevo.squashfs" "$SQ" "${extra[@]}" -compliance no_emul_toc >/dev/null 2>&1
# md5sum.txt de casper, si existe, se rehace para que la verificación de la ISO no falle
if xorriso -indev "$SALE" -ls /md5sum.txt >/dev/null 2>&1; then
  mkdir -p "$T/iso"; xorriso -osirrox on -indev "$SALE" -extract / "$T/iso" >/dev/null 2>&1
  (cd "$T/iso" && find . -type f ! -name md5sum.txt ! -path './isolinux/*' ! -path './boot.catalog' -print0 | xargs -0 md5sum > "$T/md5sum.txt")
  T2="$SALE.tmp"; xorriso -indev "$SALE" -outdev "$T2" -boot_image any replay -map "$T/md5sum.txt" /md5sum.txt >/dev/null 2>&1 && mv "$T2" "$SALE"
fi
(cd "$(dirname "$SALE")" && sha256sum "$(basename "$SALE")" > "$(basename "$SALE").sha256")
echo "🏴 Lista: $SALE ($(du -h "$SALE" | cut -f1))"
