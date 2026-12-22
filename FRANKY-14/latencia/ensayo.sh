#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
test -d ../trabajo/Prime || bash ../preparar-fuentes.sh
if [ -e base ] || [ -e cubo/Prime ]; then echo "Ya existe un entorno de pruebas. Usa una copia nueva.";exit 1;fi
cp -a ../trabajo/dependencias/mundo-X base
cp -a ../trabajo/Prime cubo/Prime
mkdir -p cubo/Prime/deps
cp -a ../trabajo/dependencias/. cubo/Prime/deps/
patch -p1 -d cubo/Prime/deps/mundo-X < ../cubo/cambios/mundo-X.patch
bash prueba/objetos.sh
bash prueba/crear.sh original
bash prueba/crear.sh cubo
cp prueba/tiempos.csv tiempos-historicos.csv
python3 prueba/medir.py > nueva-comparacion.json
