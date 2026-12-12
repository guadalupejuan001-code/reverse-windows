#!/bin/bash
# Dentro de Ubuntu. Deja vcpu en /tmp antes de llamar. No formatea el disco.
set -eu
echo INICIO-PRUEBA
uname -r
cat /etc/os-release
cat /proc/1/comm
maquina
passwd -S root
systemctl is-system-running --wait || true
systemctl --failed --no-pager || true
maquina
cd /tmp
chmod +x vcpu
./vcpu
laplace-gzip --laplace
dd if=/bin/bash of=datos bs=65536 count=5
echo TX_BEGIN; cat /proc/uptime
gzip -c datos > tx.gz
gzip -dc tx.gz > vuelven
cmp datos vuelven
echo TX_LAPLACE; cat /proc/uptime
/usr/bin/gzip -c datos > ref.gz
/usr/bin/gzip -dc ref.gz > ref
cmp datos ref
echo TX_CONTROL; cat /proc/uptime
/usr/bin/gzip -dc tx.gz > cruce
cmp datos cruce
gzip -dc ref.gz > cruce
cmp datos cruce
echo TX_GZIP_PASS
dest=$(mktemp /root/terminal-x-prueba.XXXXXX)
echo prueba-64-16 >"$dest"
sync
cat "$dest"
rm -f "$dest"
echo PRUEBA_CORRECTA
