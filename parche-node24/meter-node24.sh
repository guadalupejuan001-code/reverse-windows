#!/usr/bin/env bash
# Mete Node.js 24.24.0 en el sistema de archivos (rootfs) de Reverse Linux.
# Es la versión con la que se verificó FRANKY 53: trae node:sqlite, que usa su
# módulo "observa" para aprender de las sesiones de OpenCode.
# Reemplaza el nodejs v18 que trae Ubuntu 24.04. No toca nada más del sistema.
#
# Uso (como root):  bash meter-node24.sh /ruta/al/rootfs
# Lo llama armar-reverse.sh (todas las ISO futuras) o parchar-iso.sh (una ISO ya hecha).
# Necesita internet para bajar Node, salvo que el .tar.gz esté junto a este script.
set -euo pipefail
R=$(realpath -e "${1:?ruta del rootfs}")
aqui=$(cd "$(dirname "$0")" && pwd)
[[ "$R" != / && -d "$R/etc" && -x "$R/usr/bin/dpkg" ]] || { echo "No parece un rootfs de Ubuntu/Debian: $R"; exit 1; }
en() { chroot "$R" "$@"; }

VERSION=24.24.0
# Binarios oficiales de Node empaquetados por GitHub (actions/node-versions).
# Son idénticos byte a byte a los de npm (node-linux-x64 / node-linux-arm64):
#   bin/node x64   33a44002e9325102d5c6b62ded489d780fa5de598991538bc3c83187718ce48f
#   bin/node arm64 b8f5804352b9aa4f85b08680b5f0f9d98b3fa1f8962ba6666b81bc9d4e1bc04d
BASE=https://github.com/actions/node-versions/releases/download/24.24.0-48338632632
declare -A NOMBRE=([amd64]=x64 [arm64]=arm64)
declare -A HUELLA=(
  [amd64]=83a2e31d5107f34a622860dedfcd67bf7161ce60138704f3c5b95b4de774fc7c
  [arm64]=5d054188817e3f5a4f9642e5495af876c3a86b7c2c02f1b1d77bb48573168c7f
)
ARQ=$(en dpkg --print-architecture)
[[ -n "${NOMBRE[$ARQ]:-}" ]] || { echo "Arquitectura sin Node 24 preparado: $ARQ"; exit 1; }
ARCHIVO="node-$VERSION-linux-${NOMBRE[$ARQ]}.tar.gz"

T=$(mktemp -d /var/tmp/node24.XXXX)
montado=()
limpiar() {
  rm -rf "$T"
  for ((i=${#montado[@]}-1; i>=0; i--)); do umount "${montado[i]}" || true; done
}
trap limpiar EXIT
for d in proc dev dev/pts; do
  mountpoint -q "$R/$d" || { mount --bind "/$d" "$R/$d"; montado+=("$R/$d"); }
done

echo "⚓ 1/4 Node.js $VERSION ($ARQ)…"
if [[ -f "$aqui/$ARCHIVO" ]]; then
  cp "$aqui/$ARCHIVO" "$T/$ARCHIVO"
else
  curl -fsSL --retry 4 -o "$T/$ARCHIVO" "$BASE/$ARCHIVO"
fi
echo "${HUELLA[$ARQ]}  $T/$ARCHIVO" | sha256sum -c --quiet || { echo "La huella de $ARCHIVO no coincide. No instalo nada."; exit 1; }

echo "⚓ 2/4 Quitando el nodejs v18 de Ubuntu…"
if en dpkg-query -W -f='${Status}' nodejs 2>/dev/null | grep -q 'ok installed'; then
  # El v18 llega con su grupo (libnode109, node-acorn, node-undici…), que se necesitan entre sí.
  # Se queda solo si algo instalado a propósito (no como pieza de otro) depende de él.
  se_iria=$(en apt-get -s purge nodejs | awk '/^Purg /{sub(/:.*/,"",$2); print $2}')
  bloquean=$(comm -12 <(echo "$se_iria" | grep -vxE 'nodejs|nodejs-doc' | sort -u) \
                      <(en apt-mark showmanual | sed 's/:.*//' | sort -u))
  if [[ -z "$bloquean" ]]; then
    # shellcheck disable=SC2086
    en env DEBIAN_FRONTEND=noninteractive apt-get purge -y -qq $se_iria >/dev/null
    # Lo que quedó suelto del grupo del v18 (solo libnode* y node-*).
    sueltos=$(en apt-get -s autoremove | awk '/^Remv /{sub(/:.*/,"",$2); print $2}' | grep -E '^(libnode[0-9]+|node-.+)$' || true)
    # shellcheck disable=SC2086
    [[ -z "$sueltos" ]] || en env DEBIAN_FRONTEND=noninteractive apt-get purge -y -qq $sueltos >/dev/null
    echo "   quitado: $(echo $se_iria $sueltos)"
  else
    echo "   se queda, porque lo necesita: $(echo $bloquean)"
    echo "   igual manda Node 24: /usr/local/bin va antes que /usr/bin en el PATH"
  fi
else
  echo "   no estaba"
fi

echo "⚓ 3/4 Instalando en /usr/local…"
# Si hay una instalación anterior de este parche, se quita primero, archivo por archivo.
LISTA=/usr/local/share/reverse/node24.archivos
if [[ -f "$R$LISTA" ]]; then
  while IFS= read -r f; do [[ -f "$R$f" || -L "$R$f" ]] && rm -f "$R$f"; done < "$R$LISTA"
fi
mkdir -p "$T/node"
tar -xzf "$T/$ARCHIVO" -C "$T/node" --no-same-owner ./bin ./include ./lib ./share
mkdir -p "$R/usr/local/share/reverse"
(cd "$T/node" && find . \( -type f -o -type l \) | sed 's|^\.|/usr/local|' | sort) > "$R$LISTA"
cp -a "$T/node/." "$R/usr/local/"
# Para scripts que llaman a /usr/bin/node directamente (si no quedó el de Ubuntu).
[[ -e "$R/usr/bin/node" ]] || ln -s /usr/local/bin/node "$R/usr/bin/node"

echo "⚓ 4/4 Comprobando dentro del sistema…"
v=$(en /usr/local/bin/node --version)
[[ "$v" == "v$VERSION" ]] || { echo "node dice $v, esperaba v$VERSION"; exit 1; }
en /usr/local/bin/node -e "const {DatabaseSync}=require('node:sqlite');const d=new DatabaseSync(':memory:');d.exec('create table t(a)');"
en /usr/local/bin/npm --version >/dev/null
echo "🏴 Node.js $v con node:sqlite y npm $(en /usr/local/bin/npm --version) listos en $R"
