#!/usr/bin/env bash
# Reverse D Linux v15: el hábitat de programas. Se instalan dentro de la raíz (chroot), por grupos:
# si un paquete de un grupo no existe, ese grupo se reintenta paquete a paquete y se apunta el que falta.
# La red usada para descargar (proxy y su certificado) se borra al terminar: no viaja en la ISO.
set -uo pipefail
R=/home/claude/work/v8/raiz; PUERTO=${PUERTO:-37153}
for d in proc sys dev dev/pts; do mountpoint -q "$R/$d" || mount --bind "/$d" "$R/$d"; done
limpia() { for d in dev/pts dev sys proc; do umount "$R/$d" 2>/dev/null || true; done; rm -f "$R/etc/apt/apt.conf.d/99red-temporal" "$R/tmp/red-temporal.crt"; }
trap limpia EXIT
cp /root/.ccr/ca-bundle.crt "$R/tmp/red-temporal.crt"
cat > "$R/etc/apt/apt.conf.d/99red-temporal" <<CONF
Acquire::http::Proxy "http://127.0.0.1:$PUERTO";
Acquire::https::Proxy "http://127.0.0.1:$PUERTO";
Acquire::https::CAInfo "/tmp/red-temporal.crt";
CONF
# Steam necesita la parte de 32 bits y el almacén "multiverse"
chroot "$R" dpkg --add-architecture i386
sed -i 's/^\(deb .* main universe\)$/\1 multiverse/' "$R/etc/apt/sources.list"
chroot "$R" apt-get -o Acquire::Retries=4 update -qq || echo "FALLO update"
grupo() { local nombre=$1; shift
  echo "== $nombre: $*"
  if ! DEBIAN_FRONTEND=noninteractive chroot "$R" apt-get -o Acquire::Retries=4 install --no-install-recommends -y -q "$@" > /tmp/qt/v15-$nombre.log 2>&1; then
    for p in "$@"; do DEBIAN_FRONTEND=noninteractive chroot "$R" apt-get -o Acquire::Retries=4 install --no-install-recommends -y -q "$p" >> /tmp/qt/v15-$nombre.log 2>&1 || echo "FALTA $p"; done
  fi; }
grupo programar clang clangd lldb golang-go rustc cargo nodejs npm python3-dev ipython3 meld gitk git-gui micro geany-plugins sqlitebrowser httpie openssh-client unzip zip p7zip-full nano universal-ctags pkg-config
grupo medios ffmpeg mpv gstreamer1.0-plugins-good gstreamer1.0-libav evince ristretto
grupo letras fonts-noto-core fonts-noto-color-emoji fonts-noto-cjk fonts-noto-mono
grupo graficos glmark2 glmark2-x11 mesa-utils-extra libgl1-mesa-dri:i386 libglx-mesa0:i386 libgl1:i386 libegl1:i386 mesa-vulkan-drivers:i386 libvulkan1:i386
grupo juegos gamemode mangohud
echo steam steam/question select "I AGREE" | chroot "$R" debconf-set-selections
echo steam steam/license note '' | chroot "$R" debconf-set-selections
grupo steam steam-installer
grupo wine wine wine64 wine32:i386
chroot "$R" apt-get clean
rm -rf "$R/var/lib/apt/lists/"*
chroot "$R" dpkg-query -W > /home/claude/work/v8/paquetes-v15.tsv
echo "listo: $(wc -l < /home/claude/work/v8/paquetes-v15.tsv) paquetes, raiz $(du -sm $R | cut -f1) MB"
