#!/usr/bin/env bash
# Reverse D Linux v13: el mismo sistema que la v12, instalado por regla.
# El sistema va en la ISO SIN comprimir (ubuntu/rootfs.raw.squashfs). El arranque no lo copia ni lo
# descomprime: reverse-cita escribe en el QSSD las páginas que Linux leyó de la ISO y el QSSD guarda
# de cada bloque la cita "esto es tal byte de la ISO" (64 bytes). Por eso la ISO pesa ~2,9 GB y
# tiene que seguir en el teléfono: el disco lee de ella.
set -euo pipefail
V=/home/claude/work/v8; R=$V/raiz; T=$V/iso13; AQUI=$(cd "$(dirname "$0")" && pwd)
rm -rf "$T"; mkdir -p "$T/ubuntu"
cp -a "$V/base-iso/EFI" "$V/base-iso/boot" "$T/"
# initrd: el de la v12 más reverse-cita y el arranque que instala por regla
gcc -O2 -static -Wall -o "$V/initrd9/bin/reverse-cita" "$AQUI/reverse-cita.c"
cp "$AQUI/init" "$V/initrd9/init"; chmod 755 "$V/initrd9/init"
(cd "$V/initrd9" && find . | LC_ALL=C sort | cpio -o -H newc --quiet --owner 0:0) > "$T/initrd"
mkdir -p "$T/pruebas-directx"
cp /home/claude/work/dx-src/invitado/dx9 /home/claude/work/dx-src/invitado/dx11 /home/claude/work/dx-src/invitado/dx12 "$T/pruebas-directx/"
rm -rf "$R"/var/lib/apt/lists/* "$R"/var/cache/apt/archives/*.deb
chroot "$R" dpkg-query -W > "$V/paquetes-v13.tsv"
nice mksquashfs "$R" "$T/ubuntu/rootfs.raw.squashfs" -noappend -noI -noD -noF -noX -b 256K -no-progress -processors 2
(cd "$T/ubuntu" && sha256sum rootfs.raw.squashfs > rootfs.raw.squashfs.sha256)
xorriso -as mkisofs -R -J -V REVERSE_LINUX -e boot/efiboot.img -no-emul-boot -o "$V/reverse-d-linux-v13.iso" "$T" 2>&1 | tail -2
rm -f "$T/ubuntu/rootfs.raw.squashfs"   # ya está dentro de la ISO; aquí solo ocupa disco
(cd "$V" && sha256sum reverse-d-linux-v13.iso > reverse-d-linux-v13.iso.sha256 && du -h reverse-d-linux-v13.iso)
