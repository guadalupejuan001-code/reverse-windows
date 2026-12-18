#!/usr/bin/env bash
# Instalador de Bucanero - navegador de mares
# Todo queda en TU carpeta de usuario (~/.local). No toca el sistema.
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/.local/share/bucanero-app"
VENV="$DEST/venv"
DATOS="$HOME/.local/share/bucanero"

echo "⚓ Instalando Bucanero en $DEST"
mkdir -p "$DEST" "$DATOS" "$HOME/.local/bin" "$HOME/.local/share/applications" \
         "$HOME/.local/share/icons/hicolor/scalable/apps"
command -v python3 >/dev/null || { echo "Falta python3. Instálalo con tu gestor de paquetes."; exit 1; }

PY=""
if python3 -c "import PyQt6.QtWebEngineWidgets, cryptography, adblock" 2>/dev/null; then
  echo "🧭 Usando el motor ya instalado en el sistema."
  PY="$(command -v python3)"
else
  # entorno propio; si el sistema ya trae PyQt6 (apt), lo reutiliza
  if [ ! -x "$VENV/bin/python" ]; then
    python3 -m venv --system-site-packages "$VENV" || {
      echo "Falta el módulo venv. En Ubuntu/Debian: sudo apt install python3-venv"; exit 1; }
  fi
  "$VENV/bin/pip" install --upgrade -q pip
  if "$VENV/bin/python" -c "import PyQt6.QtWebEngineWidgets" 2>/dev/null; then
    echo "🧭 Motor del sistema encontrado; instalando solo el bloqueador y el cifrado…"
    "$VENV/bin/pip" install -q --upgrade cryptography adblock
  else
    echo "🧭 Descargando el motor (~150 MB la primera vez)…"
    "$VENV/bin/pip" install -q --upgrade PyQt6 PyQt6-WebEngine cryptography adblock
  fi
  PY="$VENV/bin/python"
fi

rm -rf "$DEST/listas"
cp -r "$DIR/bucanero.py" "$DIR/escudo.py" "$DIR/bucanero.svg" "$DIR/scriptlets.json" "$DIR/LICENCIAS.txt" "$DIR/puerto.html" "$DIR/puerto3d.html" "$DIR/puerto3d.js" \
      "$DIR/listas" "$DEST/"
cp "$DIR/bucanero.svg" "$HOME/.local/share/icons/hicolor/scalable/apps/bucanero.svg"

# Corrector ortográfico en español (si el sistema tiene las herramientas)
CONV="$(command -v qwebengine_convert_dict || ls /usr/lib/qt6/libexec/qwebengine_convert_dict 2>/dev/null || true)"
DIC="$(ls /usr/share/hunspell/es_MX.dic /usr/share/hunspell/es_ES.dic /usr/share/hunspell/es_*.dic 2>/dev/null | head -1 || true)"
if [ -n "$CONV" ] && [ -n "$DIC" ]; then
  mkdir -p "$DATOS/diccionarios"
  "$CONV" "$DIC" "$DATOS/diccionarios/$(basename "${DIC%.dic}").bdic" >/dev/null 2>&1 \
    && echo "✔ Corrector ortográfico en español activado."
else
  echo "ℹ Para el corrector ortográfico: sudo apt install hunspell-es qt6-webengine-dev-tools  y vuelve a ejecutar este instalador."
fi

cat > "$HOME/.local/bin/bucanero" <<EOS
#!/usr/bin/env bash
exec "$PY" "$DEST/bucanero.py" "\$@"
EOS
chmod +x "$HOME/.local/bin/bucanero"

cat > "$HOME/.local/share/applications/bucanero.desktop" <<EOS
[Desktop Entry]
Type=Application
Name=Bucanero
GenericName=Navegador web
Comment=Navegador de mares
Exec=$HOME/.local/bin/bucanero %U
Icon=bucanero
Terminal=false
Categories=Network;WebBrowser;
MimeType=text/html;application/xhtml+xml;x-scheme-handler/http;x-scheme-handler/https;
StartupWMClass=bucanero
Actions=privada;

[Desktop Action privada]
Name=Ventana privada
Exec=$HOME/.local/bin/bucanero --privado
EOS
update-desktop-database "$HOME/.local/share/applications" 2>/dev/null || true

# Navegador predeterminado: los enlaces de todo el sistema se abren en Bucanero
if xdg-settings set default-web-browser bucanero.desktop 2>/dev/null || \
   xdg-mime default bucanero.desktop x-scheme-handler/http x-scheme-handler/https text/html 2>/dev/null; then
  echo "✔ Bucanero es tu navegador predeterminado."
else
  echo "ℹ No se pudo fijar como predeterminado; hazlo desde Configuración > General."
fi

# Video protegido (Netflix, Disney+, Spotify): el motor del sistema trae los códecs H.264/AAC
if command -v apt >/dev/null && ! python3 -c "import PyQt6.QtWebEngineWidgets" 2>/dev/null; then
  echo "ℹ Para Netflix/Disney+/Spotify con todos los códecs instala el motor del sistema:"
  echo "    sudo apt install python3-pyqt6.qtwebengine   y vuelve a ejecutar este instalador."
fi

FALTAN=""
for lib in libxkbcommon-x11.so.0 libxcb-cursor.so.0 libnss3.so libasound.so.2; do
  ldconfig -p 2>/dev/null | grep -q "$lib" || FALTAN="$FALTAN $lib"
done
[ -n "$FALTAN" ] && echo "⚠ Puede faltar:$FALTAN  (Ubuntu: sudo apt install libxkbcommon-x11-0 libxcb-cursor0 libnss3 libasound2t64)"

cat > "$HOME/.local/share/bucanero-desinstalar.sh" <<EOS
#!/usr/bin/env bash
rm -rf "$DEST" "$HOME/.local/bin/bucanero" "$HOME/.local/share/applications/bucanero.desktop" \
       "$HOME/.local/share/icons/hicolor/scalable/apps/bucanero.svg"
echo "Bucanero desinstalado (tus datos siguen en $DATOS)."
EOS
chmod +x "$HOME/.local/share/bucanero-desinstalar.sh"
echo
echo "🏴 ¡Listo! Ábrelo desde el menú de aplicaciones (Bucanero) o con:  bucanero"
