#!/bin/busybox sh
# Init de Terminal-X: Linux x86-64 dentro de Mundo X. La consola es COM1 (ttyS0).
/bin/busybox --install -s /bin
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null
mkdir -p /dev/pts /dev/shm /run /mnt/disco
mount -t devpts devpts /dev/pts
mount -t tmpfs shm /dev/shm
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
hostname mundo-x
ip link set lo up 2>/dev/null
# Red: tarjeta virtio-net detrás del NAT de la app (10.0.2.15, puerta 10.0.2.2).
if [ -d /sys/class/net/eth0 ]; then
  udhcpc -i eth0 -q -n -t 4 -T 1 -s /etc/udhcpc.script >/dev/null 2>&1 \
    && echo "red: eth0 $(ip -4 -o addr show eth0 | awk '{print $4}')" \
    || echo "red: eth0 sin respuesta de DHCP"
fi
# El disco NVMe se conserva entre arranques: si ya tiene sistema de archivos, se monta.
if [ -b /dev/nvme0n1p1 ]; then
  mount -t ext4 /dev/nvme0n1p1 /mnt/disco 2>/dev/null && echo "disco: /dev/nvme0n1p1 montado en /mnt/disco"
fi
cat /etc/banner
# La pantalla (framebuffer EFI de la placa) tiene su propia shell en tty1,
# con el teclado PS/2; la terminal serie sigue en ttyS0.
if [ -c /dev/tty1 ]; then
  teclas-es /dev/tty1 2>/dev/null  # á é í ó ú ñ ü ¿ ¡ con AltGr, como los manda la app
  ( while true; do
      # tty1 is opened after setsid, so it becomes the shell's controlling terminal.
      setsid sh -c 'exec </dev/tty1 >/dev/tty1 2>&1; cat /etc/banner; exec sh -l'
    done ) &
fi
echo "MUNDO_X_LINUX_USERSPACE_OK"
while true; do
  setsid cttyhack sh -l
  echo "[init] la shell salio; abriendo otra"
done
