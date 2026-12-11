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
# El disco NVMe se conserva entre arranques: si ya tiene sistema de archivos, se monta.
if [ -b /dev/nvme0n1p1 ]; then
  mount -t ext4 /dev/nvme0n1p1 /mnt/disco 2>/dev/null && echo "disco: /dev/nvme0n1p1 montado en /mnt/disco"
fi
cat /etc/banner
echo "MUNDO_X_LINUX_USERSPACE_OK"
while true; do
  setsid cttyhack sh -l
  echo "[init] la shell salio; abriendo otra"
done
