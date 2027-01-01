#!/bin/sh
# franky · lo instala la app en Reverse Linux (lo teclea en COM1 una vez, como root):
#   wget -qO- http://10.0.2.2:5152/franky/instalar | sh
# Deja FRANKY 53 en /home/franky/REVERSE y su puente como servicio que arranca con el sistema.
# Repetirlo no borra la memoria de FRANKY: solo pone al día el puente y, si cambió, la edición de FRANKY.
set -eu
APP=http://10.0.2.2:5152
V=/opt/franky
id franky >/dev/null 2>&1 || useradd -m -s /bin/bash franky
mkdir -p "$V"
wget -q -T 60 -O "$V/franky-puente.py" "$APP/franky/puente.py"
wget -q -T 300 -O "$V/FRANKY-53.sh.nuevo" "$APP/franky/FRANKY-53.sh"
chmod 755 "$V/franky-puente.py"; chmod 644 "$V/FRANKY-53.sh.nuevo"
# Para que FRANKY estudie PDFs (/estudiar) hace falta pdftotext.
# La APK trae el paquete que corresponde a la poppler de la ISO (24.02.0-1ubuntu9.11): no necesita red.
if ! command -v pdftotext >/dev/null 2>&1 && wget -q -T 60 -O /tmp/poppler-utils.deb "$APP/franky/poppler-utils.deb"; then
  dpkg -i /tmp/poppler-utils.deb >/dev/null 2>&1 || true
  rm -f /tmp/poppler-utils.deb
fi
if ! command -v pdftotext >/dev/null 2>&1; then
  { DEBIAN_FRONTEND=noninteractive apt-get install -y -qq poppler-utils || { apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq poppler-utils; }; } >/dev/null 2>&1 \
    || echo "franky: sin pdftotext por ahora (sin red); FRANKY estudiará texto y lo intentará de nuevo luego"
fi
if ! cmp -s "$V/FRANKY-53.sh.nuevo" "$V/FRANKY-53.sh" 2>/dev/null || [ ! -x /home/franky/REVERSE/iniciar ]; then
  mv -f "$V/FRANKY-53.sh.nuevo" "$V/FRANKY-53.sh"
  su - franky -c "bash $V/FRANKY-53.sh --aqui --estado </dev/null" >/dev/null 2>&1 || su - franky -c "bash $V/FRANKY-53.sh --aqui --estado </dev/null"
else
  rm -f "$V/FRANKY-53.sh.nuevo"
fi
cat > /etc/systemd/system/franky-puente.service <<'EOF'
[Unit]
Description=franky · puente entre FRANKY y la app del teléfono
After=network-online.target
[Service]
User=franky
WorkingDirectory=/home/franky
# node guarda lo que ya compiló de FRANKY y no lo vuelve a compilar en cada arranque (medido: 12 % menos trabajo al arrancar)
Environment=NODE_COMPILE_CACHE=/home/franky/.cache/node
ExecStart=/usr/bin/python3 /opt/franky/franky-puente.py
Restart=always
RestartSec=3
[Install]
WantedBy=multi-user.target
EOF
systemctl daemon-reload
systemctl enable franky-puente.service >/dev/null 2>&1
systemctl restart franky-puente.service
echo "franky listo: FRANKY 53 y su puente con la app"
