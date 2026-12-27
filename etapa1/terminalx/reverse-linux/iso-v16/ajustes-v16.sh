#!/usr/bin/env bash
# Reverse D Linux v16, graficos: la CPU deja de pintar lo que puede pintar la grafica.
#   ajustes-v16.sh [raiz]     raiz del sistema que se va a empaquetar; con "/" se aplica a la maquina encendida (como root)
# OJO: necesita un APK con el motor OpenGL que ya entiende a GTK4 (sombreadores.patch). Con uno anterior, las ventanas
# GTK4 saldrian mal pintadas, porque la linea que se quita aqui era justo lo que las mandaba a la CPU.
set -euo pipefail
R=${1:-/home/claude/work/v8/raiz}; R=${R%/}; AQUI=$(cd "$(dirname "$0")" && pwd)
python3 - "$R" <<'PY'
import os, re, sys
raiz = sys.argv[1]; so = '/usr/local/lib/reverse/reverse-memoria.so'
for f in ('/home/x/.xinitrc', '/etc/skel/.xinitrc', '/root/.xinitrc'):
    f = raiz + f
    if not os.path.isfile(f): continue
    sale = []
    for l in open(f).read().split('\n'):
        if not l.lstrip().startswith('#') and 'GSK_RENDERER' in l:   # 1) GTK4 pinta con la grafica
            l = re.sub(r'[ \t]*\bGSK_RENDERER(=\S*)?', '', l).strip()
            if re.fullmatch(r'(export)?\s*(#.*)?', l): continue
        sale.append(l)
    # 2) memoria de imagenes y bordes: antes de abrir el primer programa del escritorio
    if not any('reverse-memoria' in l for l in sale):
        sale.insert(1 if sale[0].startswith('#!') else 0, f'[ -r {so} ] && export LD_PRELOAD={so}${{LD_PRELOAD:+:$LD_PRELOAD}}   # imagenes y bordes repetidos se quedan en la grafica')
    # 3) Qt5 manda ordenes (letras, rectangulos) en vez de la ventana ya pintada por la CPU. Viene apagado de fabrica.
    if not any('QT_XCB_NATIVE_PAINTING' in l for l in sale):
        sale.insert(1 if sale[0].startswith('#!') else 0, 'export QT_XCB_NATIVE_PAINTING=1   # los programas Qt5 pintan con la grafica')
    open(f, 'w').write('\n'.join(sale))
PY
mkdir -p "$R/usr/local/lib/reverse"
gcc -O2 -w -shared -fPIC -Wl,-z,lazy $(pkg-config --cflags cairo xrender) "$AQUI/memoria/reverse-memoria.c" -o "$R/usr/local/lib/reverse/reverse-memoria.so" -ldl
# 4) Geany pinta cada renglon directo, sin lienzo aparte (necesita geany-common y libgtk-3-dev donde se arma la ISO)
G=/usr/lib/x86_64-linux-gnu/geany
if [ -d "$R$G" ]; then
  gcc -O2 -w -shared -fPIC $(pkg-config --cflags geany) "$AQUI/geany/reverse-directo.c" -o "$R$G/reverse-directo.so"
  for h in /home/x /etc/skel; do
    [ -d "$R$h" ] || continue
    python3 "$AQUI/geany/enciende.py" "$R$h/.config/geany/geany.conf" "$G/reverse-directo.so"
    chown --reference="$R$h" "$R$h/.config" "$R$h/.config/geany" "$R$h/.config/geany/geany.conf"
  done
fi
echo "graficos v16 aplicados"
