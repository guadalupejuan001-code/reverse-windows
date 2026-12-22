#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
root="$PWD"
test ! -e trabajo || { echo 'La carpeta trabajo ya existe. Se conserva intacta.'; exit 1; }
tmp=$(mktemp -d "$root/.extraccion.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
cat fuentes/Prime-14.tar.gz.0{1,2,3,4,5} > "$tmp/Prime-14.tar.gz"
cp fuentes/RDL-14.tar.gz "$tmp/"
(cd "$tmp"; sha256sum -c "$root/fuentes/SHA256SUMS")
mkdir -p "$tmp/trabajo"
tar -xzf "$tmp/Prime-14.tar.gz" -C "$tmp/trabajo"
tar -xzf "$tmp/RDL-14.tar.gz" -C "$tmp/trabajo"
cp iso/puerto.bin "$tmp/trabajo/Prime/android/app/src/main/assets/linux/puerto.bin"
(cd "$tmp/trabajo/Prime";sha256sum -c ../fuentes.sha256)
mv "$tmp/trabajo" "$root/"
echo "Fuentes listas en $root/trabajo. Los parches de la 14 ya están aplicados."
