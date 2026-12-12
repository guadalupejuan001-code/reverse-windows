#!/bin/bash
# Reconstruye terminal-x.iso: Linux 6.18.67 (stub EFI, initramfs con BusyBox 1.36.1
# estático) dentro de una ISO con catálogo El Torito EFI, como las de Windows.
# Uso: bash construir.sh DIRECTORIO_DE_TRABAJO   (necesita gcc, make, flex, bison,
# libelf-dev, bc, lz4, dosfstools, mtools, python3-pycdlib, binutils)
set -euo pipefail
aqui=$(cd "$(dirname "$0")" && pwd)
w=$(realpath "${1:?directorio de trabajo}")
mkdir -p "$w"
[ -d "$w/linux" ] || git clone --depth 1 --branch v6.18.67 https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git "$w/linux"
[ -d "$w/busybox" ] || git clone --depth 1 --branch 1_36_1 https://git.busybox.net/busybox "$w/busybox"
[ -d "$w/e2fsprogs" ] || git clone --depth 1 --branch v1.47.2 https://github.com/tytso/e2fsprogs.git "$w/e2fsprogs"
cp "$aqui/busybox.config" "$w/busybox/.config"
# Alpine Linux 3.25.0 x86_64 (el minirootfs oficial, publicado también en GitHub), que
# la ISO instala en el disco: un Linux completo con apk sobre este kernel.
[ -d "$w/docker-alpine" ] || git clone --depth 1 --branch v3.25 https://github.com/alpinelinux/docker-alpine "$w/docker-alpine"
alpine_tgz="$w/docker-alpine/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz"
echo "9b9c3d16588f389158bd85c11ceabcc51da96ed47dd663fd2bd65d95b1e17220245a18c3776b4dbec00d2c2d0e18434bfe0f8f0a953ef3bca93144a21e1ab007  $alpine_tgz" | sha512sum -c -
cp "$alpine_tgz" "$aqui/rootfs/alpine-minirootfs.tar.gz"
echo 3.25.0 > "$aqui/rootfs/alpine-version"
gcc -static -Os -s -o "$aqui/rootfs/teclas-es" "$aqui/teclas-es.c"  # á ñ ¿ con AltGr en tty1
gcc -static -O2 -s -o "$aqui/rootfs/tono" "$aqui/tono.c" -lm        # pitido por /dev/dsp (virtio-snd)
gcc -static -O2 -s -o "$aqui/rootfs/tamano" "$aqui/tamano.c"         # tamaño de la terminal de Android
# ext4 con journal: mke2fs, tune2fs, resize2fs y e2fsck estáticos.
(cd "$w/e2fsprogs" && ./configure --disable-nls --disable-fuse2fs --disable-uuidd --disable-defrag \
   --disable-debugfs --disable-imager --disable-elf-shlibs --enable-static LDFLAGS=-static >/dev/null &&
 make -j"$(nproc)" libs >/dev/null && make -C misc mke2fs tune2fs >/dev/null && make -C resize resize2fs >/dev/null &&
 make -C e2fsck e2fsck >/dev/null)
for b in misc/mke2fs misc/tune2fs resize/resize2fs e2fsck/e2fsck; do strip -o "$aqui/rootfs/$(basename $b)" "$w/e2fsprogs/$b"; done
as --32 -o "$w/hola32.o" "$aqui/hola32.S" && ld -m elf_i386 -s -o "$aqui/rootfs/hola32" "$w/hola32.o"  # 32 bits
make -C "$w/busybox" -j"$(nproc)" busybox
sed "s#BUSYBOX#$w/busybox/busybox#; s#ROOTFS#$aqui/rootfs#" "$aqui/initramfs.list.in" > "$w/initramfs.list"
cp "$aqui/linux.config" "$w/linux/.config"
"$w/linux/scripts/config" --file "$w/linux/.config" --set-str INITRAMFS_SOURCE "$w/initramfs.list"
make -C "$w/linux" olddefconfig
# Módulos (loop, fuse, overlay, squashfs, tun, vfat...) dentro del initramfs.
make -C "$w/linux" -j"$(nproc)" modules
rm -rf "$w/mods"
make -C "$w/linux" modules_install INSTALL_MOD_PATH="$w/mods" INSTALL_MOD_STRIP=1 DEPMOD=/bin/true
python3 "$aqui/modulos.py" "$w/mods" "$(make -s -C "$w/linux" kernelrelease)" "$w/initramfs.list"
make -C "$w/linux" -j"$(nproc)" bzImage
python3 "$aqui/hacer_iso.py" "$w/linux/arch/x86/boot/bzImage" "$w/terminal-x.iso"
sha256sum "$w/terminal-x.iso"
