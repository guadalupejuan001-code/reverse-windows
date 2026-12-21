#!/usr/bin/env bash
# Reverse D Linux v12: la v11 con el cartero DirectX Mundo X v3 (lecturas por diferencias, tarjeta endurecida) y logind con tiempo, empaquetada igual que la v8
# (squashfs sin comprimir dentro de un gzip, que Laplace desempaca en nativo una vez).
set -euo pipefail
V=/home/claude/work/v8; R=$V/raiz; T=$V/iso12
rm -rf "$T"; mkdir -p "$T/ubuntu"
cp -a "$V/base-iso/EFI" "$V/base-iso/boot" "$T/"
cp "$V/base-iso/initrd" "$T/"
# pruebas DirectX Mundo X (programas de Linux que hablan con la GPU Mundo X): en el disco de instalación
mkdir -p "$T/pruebas-directx"
cp /home/claude/work/dx-src/invitado/dx9 /home/claude/work/dx-src/invitado/dx11 /home/claude/work/dx-src/invitado/dx12 "$T/pruebas-directx/"
rm -rf "$R"/var/lib/apt/lists/* "$R"/var/cache/apt/archives/*.deb
chroot "$R" dpkg-query -W > "$V/paquetes-v12.tsv"
nice mksquashfs "$R" "$V/rootfs9.raw.squashfs" -noappend -noI -noD -noF -noX -b 256K -no-progress -processors 2
stat -c "%s" "$V/rootfs9.raw.squashfs" > "$T/ubuntu/rootfs.raw.size"
nice pigz -9 -p 2 -c "$V/rootfs9.raw.squashfs" > "$T/ubuntu/rootfs.raw.gz"
rm -f "$V/rootfs9.raw.squashfs"
(cd "$T/ubuntu" && sha256sum rootfs.raw.gz > rootfs.raw.gz.sha256)
xorriso -as mkisofs -R -J -V REVERSE_LINUX -e boot/efiboot.img -no-emul-boot -o "$V/reverse-d-linux-v12.iso" "$T" 2>&1 | tail -2
(cd "$V" && sha256sum reverse-d-linux-v12.iso > reverse-d-linux-v12.iso.sha256 && du -h reverse-d-linux-v12.iso)
