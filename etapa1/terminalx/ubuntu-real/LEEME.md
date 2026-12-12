# Ubuntu 24.04 real dentro de Mundo X (nivel 2)

No es el Ubuntu "chroot" de Terminal-X (que usa el kernel de Terminal-X): aquí
arranca el **kernel de Ubuntu** (6.8.0-31-generic) con **systemd**, como en una
PC, por el UEFI de la placa Prime.

Probado (sonda x86 local, 12 dic 2026): entra solo como root en la serie,
`systemctl is-system-running` = running, `systemd-analyze` = 3 min 31 s kernel
+ 4 min 33 s espacio de usuario, red 10.0.2.15 (systemd-networkd), 8
procesadores, 1,8 GB. ~17 000 M pasos hasta el prompt.

## Cómo se arma
1. `debootstrap --variant=minbase noble rootfs` con: systemd-sysv udev kmod
   linux-image-virtual initramfs-tools squashfs-tools iproute2 iputils-ping
   ca-certificates procps less nano dbus. Agregar exfat.ko y nls_utf8.ko del
   .deb linux-modules-extra del mismo kernel y correr depmod.
2. `armar-rootfs.sh rootfs`: hostname, autologin, red DHCP, módulos y guion del
   initramfs (`terminalx-boot`, boot=terminalx) y la consola de la serie
   (`terminalx-consola.service`).
3. Árbol de la ISO: `EFI/BOOT/BOOTX64.EFI` = vmlinuz (stub EFI del kernel),
   `casper/initrd`, `ubuntu/rootfs.squashfs` (mksquashfs -comp zstd),
   `boot/efiboot.img`; luego
   `xorriso -as mkisofs -R -J -V UBUNTU_MUNDOX -e boot/efiboot.img -no-emul-boot -o ubuntu-stub.iso iso`.
4. Arranque: `PROBE_CMDLINE='initrd=\casper\initrd boot=terminalx console=tty0 console=ttyS0,115200'`
   (las opciones de arranque admiten 79 caracteres).

## Lo que aprendimos
- La placa presenta la ISO como memoria USB con sus archivos en **exFAT**: el
  initramfs necesita exfat y nls_utf8.
- `serial-getty@ttyS0` esperaba a `dev-ttyS0.device` y la consola nunca salía
  (systemd llegaba a graphical.target igual): una unidad propia sin esa espera.
- GRUB (`grub.cfg`) falla todavía al leer 0xFFFFFFFC tras varias lecturas de
  bloque; queda anotado para el firmware (y para Windows). El stub EFI del
  kernel arranca directo.
