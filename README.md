# Bucanero · navegador de Reverse Linux (Edición Linux D Reverse)

Rama de entrega del navegador **Bucanero** y del **parche** que lo mete en la ISO.

## Para meterlo en la ISO
Todo está en `parche-iso/` (ver `parche-iso/LEEME.txt`):

- **ISO ya hecha:** `sudo bash parche-iso/parchar-iso.sh reverse-linux.iso reverse-linux-bucanero.iso`
- **Desde la receta:** en `armar-reverse.sh`, después de `update-desktop-database`, agregar
  `bash "$here/parche-bucanero/meter-bucanero.sh" "$R"` (copiando `parche-iso/` como `parche-bucanero/`).

`meter-bucanero.sh` instala `bucanero_1.0.0_amd64.deb` con apt, lo deja como navegador
predeterminado (`/etc/xdg/mimeapps.list`, `x-www-browser`) y cambia Epiphany por Bucanero
en tint2, jgmenu, escritorio, `/etc/skel`, `/usr/local/bin` y los lanzadores `reverse-*.desktop`.
Epiphany queda instalado pero oculto.

## El navegador
Código en `bucanero/` (Python + Qt WebEngine/Chromium):
- `bucanero.py` navegador · `escudo.py` bloqueador (adblock-rust + listas uBlock/EasyList)
- `puerto3d.html` + `puerto3d.js` inicio 3D (fuente en `fuente-3d/`) · `puerto.html` inicio 2D
- `empaque/construir-deb.sh amd64|arm64` reconstruye el `.deb`
- `verificar_todo.py` prueba automática completa (46 comprobaciones)
- `EMPAQUETAR-EN-ISO.txt` notas para la ISO · `LICENCIAS.txt` material de terceros
