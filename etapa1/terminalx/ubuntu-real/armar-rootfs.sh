#!/bin/bash
# Prepara el Ubuntu 24.04 de debootstrap para arrancar en la placa de Mundo X.
set -e
R=$1
echo mundo-x > $R/etc/hostname
printf '127.0.0.1 localhost\n127.0.1.1 mundo-x\n::1 localhost ip6-localhost\n' > $R/etc/hosts
printf 'nameserver 10.0.2.3\n' > $R/etc/resolv.conf.terminalx
# Consola: entra sola como root en la serie (ttyS0, la terminal de la app) y en tty1.
for u in serial-getty@ttyS0 getty@tty1; do
  mkdir -p $R/etc/systemd/system/$u.service.d
  cat > $R/etc/systemd/system/$u.service.d/autologin.conf <<'X'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear --keep-baud 115200,38400,9600 %I $TERM
X
done
# Red: DHCP en la tarjeta virtio (10.0.2.15) con systemd-networkd; DNS del NAT.
mkdir -p $R/etc/systemd/network
printf '[Match]\nName=e*\n\n[Network]\nDHCP=yes\n' > $R/etc/systemd/network/20-red.network
ln -sf /lib/systemd/system/systemd-networkd.service $R/etc/systemd/system/multi-user.target.wants/systemd-networkd.service
ln -sf resolv.conf.terminalx $R/etc/resolv.conf
passwd -R $R -d root >/dev/null
# initramfs: el guion de arranque desde la ISO y sus módulos.
install -m 0755 $(dirname $0)/terminalx-boot $R/etc/initramfs-tools/scripts/terminalx
printf 'isofs\noverlay\nloop\nusb-storage\nuas\nsd_mod\nsr_mod\nnvme\n' >> $R/etc/initramfs-tools/modules
sed -i 's/^COMPRESS=.*/COMPRESS=zstd/' $R/etc/initramfs-tools/initramfs.conf
for m in proc sys dev; do mountpoint -q $R/$m || mount --bind /$m $R/$m; done
chroot $R update-initramfs -c -k all 2>&1 | tail -2 || chroot $R update-initramfs -u -k all 2>&1 | tail -2
for m in dev sys proc; do umount $R/$m; done
ls -la $R/boot/
# La serie con una unidad propia (terminalx-consola.service) que no espera a dev-ttyS0.device:
# con serial-getty@ttyS0 systemd llegaba a graphical.target y la consola nunca aparecía.
# (La unidad se copia de files/terminalx-consola.service.)
install -m 0644 $(dirname $0)/terminalx-consola.service $R/etc/systemd/system/terminalx-consola.service
ln -sf /etc/systemd/system/terminalx-consola.service $R/etc/systemd/system/multi-user.target.wants/terminalx-consola.service
ln -sf /dev/null $R/etc/systemd/system/serial-getty@ttyS0.service
