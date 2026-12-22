#!/bin/bash
set -euo pipefail
B=$(cd "$(dirname "$0")" && pwd)
export PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether PROBE_DISPONIBLE_MIB=3072 PROBE_CMDLINE='initrd=\initrd quiet console=ttyS0 video=efifb:1280x720 txfresh nr_cpus=2'
mkdir "$B/$2"
{ time "$B/$1" "$ISO" "$B/$2/guest" 720 'TX_MEDIA /dev/sda2 exfat' ; } > "$B/$2/serie" 2> "$B/$2/medicion"
