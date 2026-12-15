#!/usr/bin/env bash
# Solo en el almacenamiento temporal de la prueba. No se publica la ISO.
set -euo pipefail
cd "$RUNNER_TEMP"
name=Win10_22H2_Spanish_Mexico_x64v1.iso
check=bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492
mapfile -t sources < <(python3 -c 'import sys,json; print(*reversed(json.load(open(sys.argv[1]))["mirror_sources"]),sep="\n")' "$1/medio.json")
for u in "${sources[@]}"; do
  [[ "$u" == https://archive.org/download/*/"$name" ]]
done
# Las tres copias que usó el ensayo r110. Cualquier alteración descarta el medio.
aria2c --max-tries=4 --connect-timeout=12 --timeout=55 --retry-wait=6 --allow-overwrite=false \
  --max-connection-per-server=4 --split=5 --min-split-size=32M --file-allocation=none --max-file-not-found=3 \
  --auto-file-renaming=false --summary-interval=30 --show-console-readout=false --check-integrity=true \
  --checksum="sha-256=$check" -o "$name" "${sources[@]}"
test "$(stat -c %s "$name")" = 5827438592
echo "$check  $name" | sha256sum --check
chmod 400 "$name"
sha256sum "$name" > registro/iso.sha256
stat -c '%s' "$name" > registro/bytes.txt
