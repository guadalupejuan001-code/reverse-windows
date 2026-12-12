#!/usr/bin/env bash
set -euo pipefail
bash etapa1/cierre/restore.sh
cd "$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
set -euo pipefail
test "$(git rev-parse HEAD)" = bbfce9a9b0785eb4fd8bab3d74019a88040c35cc
test -z "$(git status --porcelain)"
export GIT_AUTHOR_NAME="Terminal-X" GIT_AUTHOR_EMAIL="terminal-x@example.invalid"
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
t="$GITHUB_WORKSPACE/etapa1/terminalx"
echo "3ebcd9d2ab0630612072c2b0a24cdf855779604e98b6cb3893b98b78513e585e  $t/prime-terminalx.patch" | sha256sum -c -
echo "60e06ced5f263e6460f2bb263a7725ec031f697a9c6a71b7a5df31534300dba1  $t/mundo-x-terminalx.bundle" | sha256sum -c -
echo "56f6f4c047e7ea10b5ff13d5a012c9707f019328bfa8237421ab9fc9226911ed  $t/linux/terminal-x.iso" | sha256sum -c -
git apply --index "$t/prime-terminalx.patch"
git -c commit.gpgsign=false commit -q -m "Terminal-X: Linux en la placa de Prime con COM1 como terminal"
# Mundo X de Terminal-X: ENDBR64 y NOP de pista, #GP de MSR ausente, bus abierto opcional, SSE4.1.
git -C deps/mundo-X bundle verify "$t/mundo-x-terminalx.bundle"
git -C deps/mundo-X fetch --no-tags "$t/mundo-x-terminalx.bundle" refs/heads/terminal-x
git -C deps/mundo-X checkout --quiet --detach FETCH_HEAD
test "$(git -C deps/mundo-X rev-parse HEAD)" = 182ce4a7aad6b6d4bf7cf839daa7574a877b985d
test -z "$(git -C deps/mundo-X status --porcelain)"
# Variante: la pantalla inicial es la terminal, con su icono y la ISO de Linux.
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
for d in mdpi hdpi xhdpi xxhdpi xxxhdpi; do cp "$t/iconos/terminal/mipmap-$d/"*.png "android/app/src/main/res/mipmap-$d/"; done
mkdir -p android/app/src/main/assets/linux
cp "$t/linux/terminal-x.iso" android/app/src/main/assets/linux/terminal-x.iso
git add -A && git add -f android/app/src/main/assets/linux/terminal-x.iso
git -c commit.gpgsign=false commit -q -m "Terminal-X: pantalla inicial, icono e ISO de Linux"
test -z "$(git status --porcelain)"
git log --oneline -3
python3 scripts/verify_deps.py
git rev-parse HEAD > "$RUNNER_TEMP/prime-head.txt"
