#!/usr/bin/env bash
# Reverse Linux · la máquina virtual (APK) con todas las capas:
#   Prime + Terminal-X + Mundo X (como CI) → ubuntu-real/prime.patch (Laplace: gzip, SHA, AES, ChaCha20,
#   GHASH, Poly1305, RSA/DH, curvas NIST, X25519, Ed25519) → maquina.patch (ratón PS/2, teclado, ratón y
#   mando Bluetooth, elegir la ISO de Reverse Linux sin traerla dentro, contadores de Laplace).
# La APK no trae sistema: X elige la ISO de Reverse Linux (.iso o .zip) la primera vez.
set -euo pipefail
TX_HEADERS_ONLY=1 bash etapa1/terminalx/ubuntu-real/restaurar.sh
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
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
test -z "$(git status --porcelain)"
git log --oneline -4
python3 scripts/verify_deps.py
