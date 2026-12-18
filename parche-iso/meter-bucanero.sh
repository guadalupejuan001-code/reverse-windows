#!/usr/bin/env bash
# Mete Bucanero en el sistema de archivos (rootfs) de Reverse Linux y lo deja de
# navegador principal en lugar de Epiphany. No borra nada de lo que ya existe.
# Uso (como root):  bash meter-bucanero.sh /ruta/al/rootfs
# Se puede llamar desde armar-reverse.sh o lo usa parchar-iso.sh.
set -euo pipefail
R=$(realpath -e "${1:?ruta del rootfs}")
aqui=$(cd "$(dirname "$0")" && pwd)
DEB=$(ls "$aqui"/bucanero_*_amd64.deb | tail -1)
[[ "$R" != / && -d "$R/etc" && -x "$R/usr/bin/apt-get" ]] || { echo "No parece un rootfs de Ubuntu/Debian: $R"; exit 1; }
en() { chroot "$R" "$@"; }

montado=()
for d in proc sys dev dev/pts; do
  mountpoint -q "$R/$d" || { mount --bind "/$d" "$R/$d"; montado+=("$R/$d"); }
done
cp -L /etc/resolv.conf "$R/etc/resolv.conf.bucanero" 2>/dev/null || true
if [ -f "$R/etc/resolv.conf.bucanero" ]; then
  mv "$R/etc/resolv.conf" "$R/etc/resolv.conf.original" 2>/dev/null || true
  cp "$R/etc/resolv.conf.bucanero" "$R/etc/resolv.conf"
fi
limpiar() {
  [ -e "$R/etc/resolv.conf.original" ] || [ -L "$R/etc/resolv.conf.original" ] && mv -f "$R/etc/resolv.conf.original" "$R/etc/resolv.conf"
  rm -f "$R/etc/resolv.conf.bucanero" "$R/tmp/bucanero.deb"
  for ((i=${#montado[@]}-1; i>=0; i--)); do umount "${montado[i]}" || true; done
}
trap limpiar EXIT

echo "⚓ 1/4 Instalando Bucanero y sus dependencias…"
cp "$DEB" "$R/tmp/bucanero.deb"
en env DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=4 update -qq
en env DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=4 install -y -qq --no-install-recommends /tmp/bucanero.deb hunspell-es
en apt-get clean

echo "⚓ 2/4 Bucanero como navegador predeterminado…"
M="$R/etc/xdg/mimeapps.list"
mkdir -p "$(dirname "$M")"; [ -f "$M" ] || printf '[Default Applications]\n' > "$M"
for t in x-scheme-handler/http x-scheme-handler/https text/html application/xhtml+xml; do
  if grep -q "^$t=" "$M"; then sed -i "s|^$t=.*|$t=bucanero.desktop|" "$M"
  else sed -i "/^\[Default Applications\]/a $t=bucanero.desktop" "$M"; fi
done
en update-alternatives --set x-www-browser /usr/bin/bucanero >/dev/null 2>&1 || true
en update-alternatives --set gnome-www-browser /usr/bin/bucanero >/dev/null 2>&1 || true

echo "⚓ 3/4 Cambiando Epiphany por Bucanero en menú, barra, escritorio y programas propios…"
# Solo archivos de texto de configuración y lanzadores; nunca binarios.
lugares=("$R/home" "$R/etc/skel" "$R/etc/xdg" "$R/root" "$R/usr/local/bin" "$R/usr/local/share" "$R/usr/share/reverse")
for f in "$R"/usr/share/applications/reverse*.desktop; do [ -f "$f" ] && lugares+=("$f"); done
cambios=0
while IFS= read -r -d '' f; do
  grep -Iq . "$f" 2>/dev/null || continue
  grep -qE 'org\.gnome\.Epiphany|epiphany' "$f" || continue
  sed -i -E \
    -e 's#/usr/share/applications/org\.gnome\.Epiphany\.desktop#/usr/share/applications/bucanero.desktop#g' \
    -e 's#org\.gnome\.Epiphany\.desktop#bucanero.desktop#g' \
    -e 's#(Exec=)(/usr/bin/)?epiphany(-browser)?#\1/usr/bin/bucanero#g' \
    -e 's#(^|[ ,;"'"'"'(=])(/usr/bin/)?epiphany(-browser)?( |,|;|$|["'"'"')])#\1/usr/bin/bucanero\4#g' \
    -e 's#Icon=org\.gnome\.Epiphany#Icon=bucanero#g' "$f"
  cambios=$((cambios+1)); echo "   · $(realpath --relative-to="$R" "$f")"
done < <(find "${lugares[@]}" -xdev -type f -size -2M -print0 2>/dev/null)
# Epiphany se queda instalado (por si algo lo usa) pero no sale en el menú.
for d in "$R/usr/share/applications/org.gnome.Epiphany.desktop" "$R/usr/share/applications/epiphany.desktop"; do
  [ -f "$d" ] && ! grep -q '^NoDisplay=true' "$d" && sed -i '/^\[Desktop Entry\]/a NoDisplay=true' "$d"
done
echo "   $cambios archivos actualizados"

echo "⚓ 4/4 Actualizando menús e íconos…"
en update-desktop-database -q /usr/share/applications 2>/dev/null || true
for tema in "$R"/usr/share/icons/*/; do
  [ -f "$tema/index.theme" ] && en gtk-update-icon-cache -q -f "/usr/share/icons/$(basename "$tema")" 2>/dev/null || true
done
en bucanero --help >/dev/null 2>&1 || true
en test -x /usr/bin/bucanero && echo "✔ Bucanero instalado en el sistema."
