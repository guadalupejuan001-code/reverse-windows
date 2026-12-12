#!/usr/bin/env bash
# Un proceso por directorio nuevo. El archivo del invitado nunca se ejecuta en el anfitrión.
set -euo pipefail
sonda=$(realpath -e "${1:?ejecutable de la sonda Ubuntu}")
iso=$(realpath -e "${2:?ubuntu.iso}")
out=$(realpath -m "${3:?directorio nuevo}")
dir=$(cd "$(dirname "$0")" && pwd)
mkdir "$out"
mkdir "$out/web"
gcc -static -Os -s -Wall -Wextra -Werror "$dir/vcpu.c" -o "$out/web/vcpu"
cp "$dir/invitado.sh" "$out/web/probar"
python3 -m http.server 8000 --bind 127.0.0.1 --directory "$out/web" >"$out/http.log" 2>&1 &
srv=$!
trap 'kill "$srv" 2>/dev/null || true' EXIT
sleep 1
kill -0 "$srv"
export PROBE_CMDLINE='initrd=\initrd console=tty0 console=ttyS0,115200 video=efifb:1280x720 txfresh'
export PROBE_CORES=8 PROBE_THREADS=off PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether
cmd='echo; cd /tmp; wget -q -T 30 http://10.0.2.2:8000/vcpu && wget -q -T 30 http://10.0.2.2:8000/probar && bash probar; sync; echo FIN-$((6*7))|'
"$sonda" "$iso" "$out/vm" 16100 'root@mundo-x:' "$cmd" FIN-42 2> >(tee "$out/motor.log" >&2) | tee "$out/serie.log"
grep -aEq '^TX_QRAM_PASS distinct_pages=64 bytes=262144 above_4GiB=[1-9]' "$out/serie.log"
grep -aEq '^TX_VCPU_PASS mask=ffff ' "$out/serie.log"
grep -aEq '^PRUEBA_CORRECTA' "$out/serie.log"
python3 - "$out/vm/diagnostic.json" <<'PY'
import json,sys
d=json.load(open(sys.argv[1]))
assert d['laplace_periodic']['bytes']>0
assert d['laplace_stream']['gzip_ok']>0 and d['laplace_stream']['gunzip_ok']>=2
print(d['laplace_periodic'], d['laplace_stream'])
PY
