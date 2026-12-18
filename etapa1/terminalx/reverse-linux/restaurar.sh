#!/usr/bin/env bash
# Reverse Linux · la máquina virtual (APK) con todas las capas:
#   Prime + Terminal-X + Mundo X (como CI) → ubuntu-real/prime.patch (Laplace: gzip, SHA, AES, ChaCha20,
#   GHASH, Poly1305, RSA/DH, curvas NIST, X25519, Ed25519) → maquina.patch (ratón PS/2, teclado, ratón y
#   mando Bluetooth, elegir la ISO de Reverse Linux sin traerla dentro, contadores de Laplace) →
#   franky.patch (la app de IA de X: FRANKY vive dentro de Reverse Linux; «open workspace» abre el sistema).
# La APK no trae sistema: X elige la ISO de Reverse Linux (.iso o .zip) la primera vez.
set -euo pipefail
TX_HEADERS_ONLY=1 bash etapa1/terminalx/ubuntu-real/restaurar.sh
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
# Éter (traductor x86 → ARM64 de Mundo X): lo que el arranque de Reverse Linux ejecuta y antes se
# quedaba en el intérprete, medido instrucción por instrucción hasta el escritorio: desplazamientos tras
# otro productor de banderas y de 16 bits, IMUL tras otro productor, MOVZX desde AH-BH, XOR/OR/AND a RAM,
# MUL, ADC/SBB (bignum) y NOT/NEG/SETcc/BSF/BSR de Salto 1.0. Probado en ARM64 contra el intérprete (fuzz + bucles reales).
git -C deps/mundo-X apply --index "$GITHUB_WORKSPACE/etapa1/terminalx/reverse-linux/eter.patch"
GIT_AUTHOR_NAME="Reverse Linux" GIT_AUTHOR_EMAIL="reverse-linux@example.invalid" \
GIT_COMMITTER_NAME="Reverse Linux" GIT_COMMITTER_EMAIL="reverse-linux@example.invalid" \
GIT_AUTHOR_DATE=2026-12-18T12:00:00Z GIT_COMMITTER_DATE=2026-12-18T12:00:00Z \
  git -C deps/mundo-X -c commit.gpgsign=false commit -qm 'Mundo X: Éter traduce lo que el arranque de Reverse Linux usa (perfil medido)'
test "$(git -C deps/mundo-X rev-parse HEAD)" = 808bd24414baa026c6740e29509c1a97121f88a6
sed -i 's/284711885d23123805b140b153c4508157db22c9/808bd24414baa026c6740e29509c1a97121f88a6/' config/dependencies.lock.json
git add config/dependencies.lock.json
export GIT_AUTHOR_NAME="Reverse Linux" GIT_AUTHOR_EMAIL="reverse-linux@example.invalid"
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
git -c commit.gpgsign=false commit -qm "Laplace: fases 1 a 3 (resúmenes, cifrados, AEAD y clave pública)"
r="$GITHUB_WORKSPACE/etapa1/terminalx/reverse-linux"
git apply --index "$r/maquina.patch"
# La pantalla inicial es la máquina (TerminalActivity), con el ícono de Reverse Linux.
python3 - android/app/src/main/AndroidManifest.xml <<'PY'
import sys
from pathlib import Path
p=Path(sys.argv[1]); s=p.read_text()
f="""            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
"""
assert s.count(f)==1
s=s.replace(f,"")
old='            android:windowSoftInputMode="adjustResize|stateAlwaysVisible"\n            android:exported="false" />\n'
assert s.count(old)==1
new=old.replace('android:exported="false" />', 'android:exported="true">\n'+f+'        </activity>')
s=s.replace(old,new); p.write_text(s)
PY
for d in mdpi hdpi xhdpi xxhdpi xxxhdpi; do cp "$r/iconos/mipmap-$d/"*.png "android/app/src/main/res/mipmap-$d/"; done
git add -A
git -c commit.gpgsign=false commit -qm "Reverse Linux: máquina con Bluetooth, ratón y ISO elegida"
# franky: la app de IA encima de la máquina (carga, bienvenida, chats, Franky ingeniero, darle de comer,
# memoria, open workspace). FRANKY 53 y su puente viajan en la APK y se instalan solos en Reverse Linux.
git apply --index "$r/franky.patch"
mkdir -p android/app/src/main/assets/franky
cp "$r/franky/"{franky-puente.py,instalar.sh,FRANKY-53.sh,poppler-utils.deb} android/app/src/main/assets/franky/
# El empaquetador copia assets/linux; también assets/franky.
python3 - scripts/construir-apk.sh <<'PY'
import sys
from pathlib import Path
p=Path(sys.argv[1]); s=p.read_text()
a='    if [[ -d "$app/assets/linux" ]]; then cp -r "$app/assets/linux" "$package/assets/"; fi\n'
assert s.count(a)==1
s=s.replace(a,a+'    if [[ -d "$app/assets/franky" ]]; then cp -r "$app/assets/franky" "$package/assets/"; fi\n'); p.write_text(s)
PY
git add -A
git -c commit.gpgsign=false commit -qm "franky: la app de IA con Reverse Linux debajo"
test -z "$(git status --porcelain)"
git log --oneline -5
python3 scripts/verify_deps.py
