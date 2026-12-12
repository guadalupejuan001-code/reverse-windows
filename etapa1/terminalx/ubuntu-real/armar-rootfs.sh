#!/usr/bin/env bash
# Se ejecuta como root en un árbol de debootstrap nuevo, sin montar /dev del anfitrión.
set -euo pipefail
R=$(realpath -e "${1:?rootfs de Ubuntu}")
here=$(cd "$(dirname "$0")" && pwd)
[[ "$R" != / && -f "$R/etc/lsb-release" ]]
grep -qx DISTRIB_CODENAME=noble "$R/etc/lsb-release"
echo mundo-x > "$R/etc/hostname"
printf '127.0.0.1 localhost\n127.0.1.1 mundo-x\n::1 localhost ip6-localhost\n' > "$R/etc/hosts"
rm -f "$R/etc/resolv.conf"
echo 'nameserver 10.0.2.3' > "$R/etc/resolv.conf"
# Contraseña bloqueada. Sólo las TTY locales abren la shell, sin servidor remoto.
chroot "$R" passwd -l root
chroot "$R" passwd -S root | grep '^root L '
units="$R/etc/systemd/system"
mkdir -p "$units/multi-user.target.wants" "$R/etc/systemd/network" "$R/etc/sysctl.d"
printf '[Match]\nName=e*\n\n[Network]\nDHCP=ipv4\n' > "$R/etc/systemd/network/20-tx.network"
ln -sf /usr/lib/systemd/system/systemd-networkd.service "$units/multi-user.target.wants/"
ln -sf /usr/lib/systemd/system/multi-user.target "$units/default.target"
for name in serial-getty@ttyS0 getty@tty1 systemd-networkd-wait-online apt-daily apt-daily-upgrade; do
    ln -sf /dev/null "$units/$name.service"
done
for name in apt-daily apt-daily-upgrade; do ln -sf /dev/null "$units/$name.timer"; done
install -m644 "$here/terminalx-consola.service" "$units/"
install -m644 "$here/terminalx-gpu.service" "$units/"
ln -sf /etc/systemd/system/terminalx-gpu.service "$units/multi-user.target.wants/"
sed 's/serial-getty@ttyS0/getty@tty1/g;s/ttyS0/tty1/g;s/xterm-256color/linux/g' \
    "$here/terminalx-consola.service" > "$units/terminalx-pantalla.service"
for name in terminalx-consola terminalx-pantalla; do
    ln -sf "/etc/systemd/system/$name.service" "$units/multi-user.target.wants/"
done
printf 'vm.dirty_expire_centisecs = 500\nvm.dirty_writeback_centisecs = 200\n' > "$R/etc/sysctl.d/90-terminalx.conf"
mkdir -p "$R/usr/local/bin"
install -m755 "$here/terminalx-maquina" "$R/usr/local/bin/maquina"
gcc -O2 -Wall -Wextra -Werror -o "$R/usr/local/bin/prime3d" "$here/c08/prime3d.c"
gcc -Os -Wall -Wextra -Werror -o "$R/usr/local/bin/tx-vcpu" "$here/tests/vcpu.c"
install -Dm644 "$here/c08/prime_c08.h" "$R/usr/local/include/prime_c08.h"
install -Dm644 "$here/c08/prime3d.c" "$R/usr/local/share/prime-c08/prime3d.c"
install -Dm755 "$here/terminalx-validar" "$R/usr/local/libexec/terminalx-validar"
for tool in recibir al-telefono ia opencode-instalar; do
    install -m755 "$here/../linux/rootfs/$tool" "$R/usr/local/bin/"
done
for tool in tamano teclas-es; do gcc -Os -o "$R/usr/local/bin/$tool" "$here/../linux/$tool.c"; done
gcc -O2 -Wall -Wextra -Werror -o "$R/usr/local/bin/laplace-gzip" "$here/laplace-gzip.c"
for cmd in gzip pigz; do ln -sf laplace-gzip "$R/usr/local/bin/$cmd"; done
# Conservar crc/truncamiento como error del instalador incluso al extraer por tubería.
sed -i '1c#!/bin/bash' "$R/usr/local/bin/opencode-instalar"
sed -i '2i set -o pipefail' "$R/usr/local/bin/opencode-instalar"
cat > "$R/etc/profile.d/terminal-x.sh" <<'PROFILE'
export PATH="/root/.opencode/bin:$PATH"
case "$(tty)" in
    /dev/ttyS0)
        tamano /dev/ttyS0 </dev/null >/dev/null 2>&1
        echo 'Ubuntu 24.04 LTS en Mundo X · maquina muestra la placa · prime3d dibuja un cubo'
        echo 'La red y los servicios pueden terminar de iniciar en segundo plano.'
        PS1='root@mundo-x:\w# ' ;;
    /dev/tty1) teclas-es /dev/tty1 || true ;;
esac
PROFILE
: > "$R/etc/machine-id"
rm -f "$R/var/lib/dbus/machine-id" "$R/var/lib/systemd/random-seed" "$R/usr/sbin/policy-rc.d"
ln -s /etc/machine-id "$R/var/lib/dbus/machine-id"
