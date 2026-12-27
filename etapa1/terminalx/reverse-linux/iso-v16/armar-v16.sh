#!/usr/bin/env bash
# Reverse D Linux v16: el sistema de la v15 con los ajustes de video (ajustes-v16.sh: la gráfica pinta GTK4, Qt5, Geany, iconos y bordes).
# Necesita la APK con salida directa y sombreadores.patch: primero la APK, después la ISO.
# El sistema va en la ISO SIN comprimir (ubuntu/rootfs.raw.squashfs). El arranque no lo copia ni lo
# descomprime: reverse-cita escribe en el QSSD las páginas que Linux leyó de la ISO y el QSSD guarda
# de cada bloque la cita "esto es tal byte de la ISO" (64 bytes). Por eso la ISO pesa ~7 GB (el sistema pasa de 4 GB: nivel 3 de ISO, archivo en varios tramos seguidos) y
# tiene que seguir en el teléfono: el disco lee de ella.
set -euo pipefail
V=/home/claude/work/v8; R=$V/raiz; T=$V/iso16; AQUI=$(cd "$(dirname "$0")" && pwd)
bash "$AQUI/ajustes-v16.sh" "$R"
rm -rf "$T"; mkdir -p "$T/ubuntu"
cp -a "$V/base-iso/EFI" "$V/base-iso/boot" "$T/"
# initrd: el de la v12 más reverse-cita y el arranque que instala por regla
gcc -O2 -static -Wall -o "$V/initrd9/bin/reverse-cita" "$AQUI/../iso-v15/reverse-cita.c"
cp "$AQUI/../iso-v15/init" "$V/initrd9/init"; chmod 755 "$V/initrd9/init"
(cd "$V/initrd9" && find . | LC_ALL=C sort | cpio -o -H newc --quiet --owner 0:0) > "$T/initrd"
mkdir -p "$T/pruebas-directx"
cp /home/claude/work/dx-src/invitado/dx9 /home/claude/work/dx-src/invitado/dx11 /home/claude/work/dx-src/invitado/dx12 "$T/pruebas-directx/"
rm -rf "$R"/var/lib/apt/lists/* "$R"/var/cache/apt/archives/*.deb
chroot "$R" dpkg-query -W > "$V/paquetes-v16.tsv"
# El sistema como imagen ext4 de solo lectura, bloques de 4096, sin diario: cada página de cada
# archivo queda en la ISO tal cual, y al leerla Linux es una cita de la ISO (conserva su origen).
MB=$(( $(du -sm "$R" | cut -f1) * 106 / 100 + 64 ))
rm -f "$T/ubuntu/rootfs.ext4"
mke2fs -q -t ext4 -b 4096 -m 0 -O ^has_journal,^resize_inode -E lazy_itable_init=0,root_owner=0:0 -L REVERSE_D -d "$R" "$T/ubuntu/rootfs.ext4" "${MB}M"
(cd "$T/ubuntu" && sha256sum rootfs.ext4 > rootfs.ext4.sha256)
xorriso -as mkisofs -iso-level 3 -R -J -V REVERSE_LINUX -e boot/efiboot.img -no-emul-boot -o "$V/reverse-d-linux-v16.iso" "$T" 2>&1 | tail -4
rm -f "$T/ubuntu/rootfs.ext4"   # ya está dentro de la ISO; aquí solo ocupa disco
(cd "$V" && sha256sum reverse-d-linux-v16.iso > reverse-d-linux-v16.iso.sha256 && du -h reverse-d-linux-v16.iso)
