#!/usr/bin/env bash
# Construye bucanero_<version>_<arq>.deb: un programa nativo de Debian/Ubuntu.
# Uso:  bash empaque/construir-deb.sh [amd64|arm64]   (necesita: dpkg-deb, pip)
set -e
ARQ="${1:-amd64}"; VERSION="1.0.0"
RAIZ="$(cd "$(dirname "$0")/.." && pwd)"
OBRA="$(mktemp -d)"; PKG="$OBRA/bucanero_${VERSION}_${ARQ}"
case "$ARQ" in amd64) PLAT=manylinux2014_x86_64 ;; arm64) PLAT=manylinux2014_aarch64 ;; *) echo "arq no válida"; exit 1 ;; esac

mkdir -p "$PKG/DEBIAN" "$PKG/opt/bucanero/vendor" "$PKG/usr/bin" "$PKG/usr/share/applications" \
         "$PKG/usr/share/icons/hicolor/scalable/apps" "$PKG/usr/share/doc/bucanero" "$PKG/usr/share/metainfo"
cp -r "$RAIZ"/{bucanero.py,escudo.py,puerto.html,puerto3d.html,puerto3d.js,scriptlets.json,bucanero.svg,listas} "$PKG/opt/bucanero/"
cp "$RAIZ/bucanero.svg" "$PKG/usr/share/icons/hicolor/scalable/apps/bucanero.svg"
cp "$RAIZ/LICENCIAS.txt" "$PKG/usr/share/doc/bucanero/copyright"

# bloqueador precompilado (no está en apt): se incluye dentro del paquete
pip download -q adblock==0.6.0 --no-deps --only-binary :all: --platform "$PLAT" --python-version 3.10 -d "$OBRA/rueda"
python3 -m zipfile -e "$OBRA"/rueda/adblock-*.whl "$PKG/opt/bucanero/vendor/"
strip --strip-unneeded "$PKG"/opt/bucanero/vendor/adblock/*.so 2>/dev/null || true

cat > "$PKG/usr/bin/bucanero" <<'EOF'
#!/bin/sh
exec /usr/bin/python3 /opt/bucanero/bucanero.py "$@"
EOF
chmod 755 "$PKG/usr/bin/bucanero"

cat > "$PKG/usr/share/applications/bucanero.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Bucanero
GenericName=Navegador web
Comment=Navegador de mares
Exec=/usr/bin/bucanero %U
Icon=bucanero
Terminal=false
Categories=Network;WebBrowser;
MimeType=text/html;application/xhtml+xml;x-scheme-handler/http;x-scheme-handler/https;
StartupWMClass=bucanero
StartupNotify=true
Keywords=web;internet;navegador;browser;
Actions=nueva;privada;

[Desktop Action nueva]
Name=Ventana nueva
Exec=/usr/bin/bucanero

[Desktop Action privada]
Name=Ventana privada
Exec=/usr/bin/bucanero --privado
EOF

cat > "$PKG/usr/share/metainfo/bucanero.metainfo.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>bucanero</id><name>Bucanero</name><summary>Navegador de mares</summary>
  <metadata_license>CC0-1.0</metadata_license><project_license>GPL-3.0-or-later</project_license>
  <description><p>Navegador web con bloqueador de anuncios, bóveda de contraseñas cifrada y DNS cifrado.</p></description>
  <launchable type="desktop-id">bucanero.desktop</launchable>
  <releases><release version="$VERSION"/></releases>
</component>
EOF

TAM=$(du -sk "$PKG" | cut -f1)
cat > "$PKG/DEBIAN/control" <<EOF
Package: bucanero
Version: $VERSION
Section: web
Priority: optional
Architecture: $ARQ
Installed-Size: $TAM
Maintainer: Reverse Linux <bucanero@reverse.local>
Depends: python3 (>= 3.10), python3-pyqt6, python3-pyqt6.qtwebengine, python3-pyqt6.qtwebchannel, python3-cryptography, libxcb-cursor0, xdg-utils
Recommends: hunspell-es, qt6-webengine-dev-tools
Provides: www-browser
Description: Bucanero, navegador de mares
 Navegador web basado en Chromium (Qt WebEngine) con bloqueador de
 anuncios y rastreadores, aviso de sitios peligrosos, HTTPS obligatorio,
 DNS cifrado, bóveda de contraseñas cifrada (AES-256) y página de inicio
 animada con el barco El Bucanero.
EOF

cat > "$PKG/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
  # navegador predeterminado del sistema
  update-alternatives --install /usr/bin/x-www-browser x-www-browser /usr/bin/bucanero 200
  update-alternatives --install /usr/bin/gnome-www-browser gnome-www-browser /usr/bin/bucanero 200
  # que http, https y html se abran con Bucanero para todos los usuarios
  M=/etc/xdg/mimeapps.list
  [ -f "$M" ] || printf '[Default Applications]\n' > "$M"
  grep -q '^\[Default Applications\]' "$M" || printf '\n[Default Applications]\n' >> "$M"
  for t in x-scheme-handler/http x-scheme-handler/https text/html application/xhtml+xml; do
    grep -q "^$t=" "$M" || sed -i "/^\[Default Applications\]/a $t=bucanero.desktop" "$M"
  done
  # corrector ortográfico en español si están las herramientas
  CONV=$(command -v qwebengine_convert_dict || ls /usr/lib/qt6/libexec/qwebengine_convert_dict 2>/dev/null || true)
  DIC=$(ls /usr/share/hunspell/es_MX.dic /usr/share/hunspell/es_ES.dic /usr/share/hunspell/es_*.dic 2>/dev/null | head -1 || true)
  if [ -n "$CONV" ] && [ -n "$DIC" ]; then
    mkdir -p /usr/share/qt6/qtwebengine_dictionaries
    "$CONV" "$DIC" "/usr/share/qt6/qtwebengine_dictionaries/$(basename "${DIC%.dic}").bdic" >/dev/null 2>&1 || true
  fi
  command -v update-desktop-database >/dev/null && update-desktop-database -q /usr/share/applications || true
  command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q /usr/share/icons/hicolor || true
  # precompilar el código para que abra más rápido
  python3 -m compileall -q /opt/bucanero >/dev/null 2>&1 || true
fi
exit 0
EOF
cat > "$PKG/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ]; then
  update-alternatives --remove x-www-browser /usr/bin/bucanero || true
  update-alternatives --remove gnome-www-browser /usr/bin/bucanero || true
  sed -i '/=bucanero.desktop$/d' /etc/xdg/mimeapps.list 2>/dev/null || true
  find /opt/bucanero -name '__pycache__' -type d -exec rm -rf {} + 2>/dev/null || true
fi
exit 0
EOF
chmod 755 "$PKG/DEBIAN/postinst" "$PKG/DEBIAN/prerm"
find "$PKG/opt" -type d -exec chmod 755 {} +; find "$PKG/opt" -type f -exec chmod 644 {} +
chmod 755 "$PKG"/opt/bucanero/vendor/adblock/*.so

dpkg-deb --root-owner-group --build "$PKG" "$RAIZ/empaque/" >/dev/null
echo "Listo: $RAIZ/empaque/bucanero_${VERSION}_${ARQ}.deb"
rm -rf "$OBRA"
