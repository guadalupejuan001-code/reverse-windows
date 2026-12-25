#!/usr/bin/env bash
# Reverse D Linux v15: ajustes del sistema sobre la raíz (se aplican después de programas-v15.sh).
set -euo pipefail
R=/home/claude/work/v8/raiz; AQUI=$(cd "$(dirname "$0")" && pwd)
# 1) Iconos nuevos (papelera, editor de código, centro de programas)
I=$R/usr/share/icons/Reverse/scalable
cp "$AQUI/iconos/user-trash.svg" "$I/places/user-trash.svg"
cp "$AQUI/iconos/reverse-editor.svg" "$I/apps/reverse-editor.svg"; cp "$AQUI/iconos/reverse-editor.svg" "$I/apps/geany.svg"
cp "$AQUI/iconos/reverse-programas.svg" "$I/apps/reverse-programas.svg"; cp "$AQUI/iconos/reverse-programas.svg" "$I/apps/system-software-install.svg"
[ -e "$R/usr/share/icons/Reverse/icon-theme.cache" ] && chroot "$R" gtk-update-icon-cache -q -f /usr/share/icons/Reverse || true
# 2) Nombres que dicen qué programa es
for d in "$R/home/x/Escritorio" "$R/etc/skel/Escritorio"; do
  [ -d "$d" ] || continue
  [ -e "$d/reverse-editor.desktop" ] && sed -i 's/^Name=.*/Name=Geany (código)/' "$d/reverse-editor.desktop"
  [ -e "$d/reverse-programas.desktop" ] && sed -i 's/^Name=.*/Name=Centro de programas/' "$d/reverse-programas.desktop"
  [ -e "$d/reverse-franky.desktop" ] && sed -i 's/^Name=.*/Name=Franky (IA)/' "$d/reverse-franky.desktop"
  # Steam en el escritorio
  if [ -e "$R/usr/share/applications/steam.desktop" ]; then cp "$R/usr/share/applications/steam.desktop" "$d/steam.desktop"; sed -i "s/^Name=Install Steam/Name=Steam/" "$d/steam.desktop"; chmod 755 "$d/steam.desktop"; fi
done
chroot "$R" chown -R x:x /home/x/Escritorio 2>/dev/null || true
# 3) El usuario puede abrir la gráfica directamente (grupo render)
for u in x franky; do chroot "$R" id "$u" >/dev/null 2>&1 && chroot "$R" usermod -aG render,video "$u" || true; done
# 4) Aviso de arranque que sobraba (falta pam_lastlog en esta versión de Ubuntu)
sed -i '/pam_lastlog.so/d' "$R/etc/pam.d/login"
# 5) OpenGL: si la tarjeta habla el idioma del motor OpenGL Mundo X (virgl), los programas van directo por él.
#    Si no (APK anterior), queda como antes: OpenGL por Vulkan (Zink sobre Venus).
python3 - "$R/usr/local/lib/reverse/gpu-entorno.sh" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
a='    export MESA_LOADER_DRIVER_OVERRIDE=zink         # OpenGL por Vulkan (Venus) en vez de virgl\n'
if a in s:
    s=s.replace(a,'''    # OpenGL: la tarjeta anuncia en su primer bit si habla el idioma del motor OpenGL Mundo X (virgl).
    # Con el motor, cada programa OpenGL pinta directo en la gráfica; sin él, OpenGL va por Vulkan (Zink sobre Venus).
    if [ "$(cat /sys/bus/pci/devices/$REVERSE_GPU_PCI/virtio*/features 2>/dev/null | cut -c1)" = 1 ]; then
      export REVERSE_GPU_OPENGL=motor
    else
      export REVERSE_GPU_OPENGL=zink MESA_LOADER_DRIVER_OVERRIDE=zink
    fi
''')
    s=s.replace("#      Vulkan = Venus (la GPU de la máquina); OpenGL = Zink sobre ese Vulkan; DXVK y VKD3D-Proton van por\n#      el mismo Vulkan. Un solo canal para OpenGL, Vulkan y DirectX.","#      Vulkan = Venus (la GPU de la máquina); OpenGL = motor OpenGL Mundo X (virgl) si la tarjeta lo anuncia,\n#      si no Zink sobre ese Vulkan; DXVK y VKD3D-Proton van por Vulkan.")
    open(p,'w').write(s); print("gpu-entorno: OpenGL por el motor")
else: print("gpu-entorno: ya estaba")
PY
grep -q REVERSE_GPU_OPENGL "$R/home/x/.xinitrc" || sed -i 's/MESA_VK_DEVICE_SELECT MESA_LOADER_DRIVER_OVERRIDE/MESA_VK_DEVICE_SELECT MESA_LOADER_DRIVER_OVERRIDE REVERSE_GPU_OPENGL/' "$R/home/x/.xinitrc" "$R/etc/skel/.xinitrc"
echo "ajustes aplicados"
