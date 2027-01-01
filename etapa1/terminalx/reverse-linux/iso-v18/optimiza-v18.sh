#!/usr/bin/env bash
# Reverse D Linux v18: lo que el sistema hacía sin que nadie lo pidiera. $1: la raíz del sistema.
# Medido en la máquina con la v17: el arranque gastaba tiempo en servicios que no aplican aquí, una prueba de la tarjeta
# vieja fallaba en cada arranque, y la consola de la app (root por el puerto serie) levantaba un segundo juego de sonido.
# Nada cambia de sitio en el disco: sólo se quitan enlaces y se añaden archivos pequeños nuevos.
set -euo pipefail
R=$1; S=$R/etc/systemd/system
# 1. La prueba de la tarjeta Prime C08 (ya no existe: la GPU es la Mundo X): fallaba en cada arranque.
rm -f "$S/multi-user.target.wants/terminalx-gpu.service"
# 2. Tareas de servidor que aquí no hacen nada útil: repasos del disco, recorte, copias de la lista de paquetes,
#    noticias, y actualizaciones que arrancan solas (el Centro de programas las lanza cuando el usuario quiere).
for t in apt-daily-upgrade.timer apt-daily.timer dpkg-db-backup.timer e2scrub_all.timer fstrim.timer motd-news.timer; do rm -f "$S/timers.target.wants/$t"; done
rm -f "$S/multi-user.target.wants/e2scrub_reap.service" "$S/sysinit.target.wants/systemd-pstore.service"
# 3. Montajes y anotaciones que sólo sirven para depurar el núcleo o para servidores.
for u in sys-kernel-debug.mount sys-kernel-tracing.mount dev-hugepages.mount systemd-update-utmp.service systemd-update-utmp-runlevel.service e2scrub_reap.service; do
  [ -e "$S/$u" ] || [ -L "$S/$u" ] || ln -s /dev/null "$S/$u"
done
# 4. El registro del sistema vive en memoria y es pequeño: no escribe en el disco a cada línea.
mkdir -p "$R/etc/systemd/journald.conf.d"
printf '[Journal]\nStorage=volatile\nRuntimeMaxUse=16M\nForwardToSyslog=no\nForwardToWall=no\n' > "$R/etc/systemd/journald.conf.d/reverse.conf"
# 5. root (la consola de la app) no necesita su propio sonido ni agentes de llaves: el escritorio es del usuario x.
U=$R/root/.config/systemd/user; mkdir -p "$U"
for u in pipewire.service pipewire.socket pipewire-pulse.service pipewire-pulse.socket wireplumber.service filter-chain.service \
         gpg-agent.socket gpg-agent-browser.socket gpg-agent-extra.socket gpg-agent-ssh.socket dirmngr.socket keyboxd.socket; do
  [ -L "$U/$u" ] || ln -s /dev/null "$U/$u"
done
chown -R 0:0 "$R/root/.config"
# 6. El núcleo en reposo: cuentas de memoria cada 10 s (no cada 1), sin vigilante de cuelgues por interrupción,
#    sin compactar memoria por adelantado, y la escritura atrasada cada 15 s.
mkdir -p "$R/etc/sysctl.d" "$R/etc/tmpfiles.d"
printf 'vm.stat_interval = 10\nkernel.nmi_watchdog = 0\nvm.compaction_proactiveness = 0\nvm.dirty_writeback_centisecs = 1500\n' > "$R/etc/sysctl.d/90-reverse.conf"
printf 'w /sys/kernel/mm/transparent_hugepage/khugepaged/defrag - - - - 0\n' > "$R/etc/tmpfiles.d/reverse-reposo.conf"
chown 0:0 "$R/etc/systemd/journald.conf.d/reverse.conf" "$R/etc/sysctl.d/90-reverse.conf" "$R/etc/tmpfiles.d/reverse-reposo.conf"
echo "optimiza-v18: hecho"
