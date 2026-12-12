#!/usr/bin/env bash
# Ubuntu 24.04 amd64. El anfitrión debe ser Ubuntu noble amd64.
set -euo pipefail
export LC_ALL=C DEBIAN_FRONTEND=noninteractive
here=$(cd "$(dirname "$0")" && pwd)
out=$(realpath -m "${1:?directorio de salida}")
[[ $EUID == 0 && "$out" != / ]]
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf --one-file-system "$tmp"' EXIT
cd "$tmp"
R="$tmp/rootfs"
B="$tmp/initramfs"
T="$tmp/iso"
mirror=https://archive.ubuntu.com/ubuntu
debootstrap --arch=amd64 --variant=minbase --keyring=/usr/share/keyrings/ubuntu-archive-keyring.gpg \
    --include=ca-certificates noble "$R" "$mirror" > "$tmp/bootstrap.log" || { tail -40 "$tmp/bootstrap.log"; exit 1; }
printf '#!/bin/sh\nexit 101\n' > "$R/usr/sbin/policy-rc.d"
chmod +x "$R/usr/sbin/policy-rc.d"
printf 'deb %s noble main universe\ndeb %s noble-updates main universe\ndeb https://security.ubuntu.com/ubuntu noble-security main universe\n' \
    "$mirror" "$mirror" > "$R/etc/apt/sources.list"
chroot "$R" apt-get -o Acquire::Retries=4 update -qq
chroot "$R" apt-get -o Acquire::Retries=4 install --no-install-recommends -y -qq systemd-sysv udev kmod \
    iproute2 iputils-ping diffutils procps less nano dbus e2fsprogs busybox-static wget curl git pigz ripgrep unzip libstdc++6 python3 python3-venv gcc make libc6-dev pkg-config jq tmux
# Paquetes de una sola ABI, verificados por APT. No se instala GRUB ni un cargador alternativo.
k=$(chroot "$R" apt-cache depends linux-image-virtual | sed -nE 's/.*Depends: linux-image-([0-9.]+-[0-9]+-generic)$/\1/p' | head -1)
[[ "$k" == 6.8.*-generic ]]
echo "Ubuntu $k"
mkdir -p "$R/tmp/kernel"
chroot "$R" chown _apt /tmp/kernel
chroot "$R" sh -ec 'cd /tmp/kernel && apt-get -o Acquire::Retries=4 download "linux-image-$1" "linux-modules-$1" "linux-modules-extra-$1"' sh "$k"
for pkg in "$R"/tmp/kernel/*.deb; do
    dpkg-deb -x "$pkg" "$tmp/packages"
    sha256sum "$pkg" | sed 's|  .*/|  |' >> "$out/kernel.sha256"
done
# Los .deb del kernel usan lib/ o usr/lib/. Extraerlos directamente sobre
# un sistema usrmerge puede sustituir el enlace /lib y romper el cargador.
for m in "$tmp"/packages/{lib,usr/lib}/modules/"$k"; do
    if [[ -d "$m" ]]; then mkdir -p "$R/lib/modules/$k"; cp -a "$m/." "$R/lib/modules/$k/"; fi
done
cp "$tmp/packages/boot/vmlinuz-$k" "$R/boot/"
# El núcleo y sus encabezados deben corresponder exactamente.
apt-get -q -y --no-install-recommends install "linux-headers-$k" build-essential
mkdir "$tmp/c08"
cp "$here"/c08/{Makefile,prime_c08.c,prime_c08.h} "$tmp/c08/"
cp "${2:?árbol restaurado de Prime}/src/c08_gpu_protocol.h" "$tmp/c08/"
make -C "/lib/modules/$k/build" M="$tmp/c08" modules
test "$(modinfo -F vermagic "$tmp/c08/prime_c08.ko" | cut -d' ' -f1)" = "$k"
strip --strip-debug "$tmp/c08/prime_c08.ko"
modinfo "$tmp/c08/prime_c08.ko" | grep -E '^(alias|description|name|vermagic|license):' > "$out/c08.txt"
(cd "$tmp/c08" && sha256sum prime_c08.ko c08_gpu_protocol.h >> "$out/c08.txt")
install -Dm644 "$tmp/c08/prime_c08.ko" "$R/lib/modules/$k/extra/prime_c08.ko"
depmod -b "$R" "$k"
mkdir -p "$T"/{EFI/BOOT,ubuntu,boot} "$B"/{bin,sbin,dev,sys,proc,run,rw,iso,lower,root,etc,ko}
cp "$R/boot/vmlinuz-$k" "$T/EFI/BOOT/BOOTX64.EFI"
cp "$R/bin/busybox" "$B/bin/"
"$B/bin/busybox" --list > "$tmp/applets"
for a in sh mount umount insmod uname cat sleep mkdir losetup sync; do
    grep -qx "$a" "$tmp/applets" || { echo "falta busybox $a"; exit 1; }
    ln -s busybox "$B/bin/$a"
done
cp -L "$R"/sbin/{mke2fs,blkid,switch_root} "$B/sbin/"
cp "$R/etc/mke2fs.conf" "$B/etc/"
while read -r f; do
    src=$(chroot "$R" readlink -f "$f")
    install -D -m755 "$R$src" "$B$f"
done < <(for tool in mke2fs blkid switch_root; do chroot "$R" /lib64/ld-linux-x86-64.so.2 --list /sbin/"$tool"; done | awk '{for (i=1;i<=NF;i++) if ($i ~ /^\//) print $i}')
chroot "$B" /sbin/mke2fs -V
chroot "$B" /sbin/blkid -V
chroot "$B" /sbin/switch_root --version
install -m755 "$here/terminalx-boot" "$B/init"
mknod -m 600 "$B/dev/console" c 5 1
mknod -m 666 "$B/dev/null" c 1 3
# Sólo los controladores de esta placa. Resolver dependencias en orden y descomprimir una vez.
for m in xhci_pci usb_storage uas sd_mod sr_mod scsi_mod nvme loop exfat nls_utf8 nls_cp437 nls_iso8859_1 \
         isofs vfat squashfs overlay ext4 virtio_pci virtio_net prime_c08; do
    if ! chroot "$R" modprobe -S "$k" --show-depends "$m" >> "$tmp/deps"; then
        case "$m" in uas|sr_mod|isofs|vfat|nls_cp437|nls_iso8859_1) echo "opcional $m" ;; *) exit 1 ;; esac
    fi
done
awk '$1=="insmod" && !seen[$2]++ {print $2}' "$tmp/deps" | while read -r f; do
    dst="/ko/$(basename "${f%.zst}")"
    case "$f" in
        *.zst) zstd -qdc "$R$f" > "$B$dst" ;;
        *.ko) cp "$R$f" "$B$dst" ;;
        *) echo "módulo no reconocido $f"; exit 1 ;;
    esac
    echo "$dst" >> "$B/modules"
done
# CPIO sin comprimir, con los módulos ya materializados. Nada de zstd en el camino EFI.
(cd "$B" && find . -print0 | LC_ALL=C sort -z | cpio --null -o -H newc > "$T/initrd")
# Mantener en el live sólo los módulos de la placa y las utilidades de la terminal.
for m in autofs autofs4 configfs tpm_crb tpm_tis dm_mod efi_pstore snd_virtio virtio_snd drm virtio_gpu evdev psmouse i8042 atkbd tun bridge veth fuse binfmt_misc udf; do
    chroot "$R" modprobe -S "$k" --show-depends "$m" >> "$tmp/deps" 2>/dev/null || true
done
mkdir "$tmp/ko"
awk '$1=="insmod" && !seen[$2]++ {print $2}' "$tmp/deps" | while read -r f; do
    install -D -m644 "$R$f" "$tmp/ko/${f#*/$k/}"
done
rm -rf "$R/lib/modules/$k/kernel"
mv "$tmp/ko/kernel" "$R/lib/modules/$k/"
depmod -b "$R" "$k"
# systemd consulta autofs4 al crear las unidades de montaje bajo demanda.
chroot "$R" modprobe -S "$k" --show-depends autofs4 || chroot "$R" modprobe -S "$k" --show-depends autofs
bash "$here/armar-rootfs.sh" "$R"
rm -rf "$R/tmp/kernel" "$R"/boot/* "$R"/var/lib/apt/lists/* "$R"/var/cache/apt/archives/*.deb
chroot "$R" dpkg-query -W > "$out/paquetes.tsv"
mksquashfs "$R" "$T/ubuntu/rootfs.squashfs" -noappend -comp lz4 -Xhc -no-progress -processors 3
mkfs.fat -C -n MUNDOXEFI "$T/boot/efiboot.img" 24576
mmd -i "$T/boot/efiboot.img" ::/EFI ::/EFI/BOOT
mcopy -i "$T/boot/efiboot.img" "$T/EFI/BOOT/BOOTX64.EFI" ::/EFI/BOOT/
xorriso -as mkisofs -R -J -V UBUNTU_MUNDOX -e boot/efiboot.img -no-emul-boot -o "$out/ubuntu.iso" "$T"
(cd "$out" && sha256sum ubuntu.iso > SHA256SUMS && cat SHA256SUMS && du -h ubuntu.iso)
