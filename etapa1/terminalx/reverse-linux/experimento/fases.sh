#!/bin/bash
rm -rf $2; PROBE_FASES=1 PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether timeout 280 $1 $3 $PWD/$2 90000000000 'root@mundo-x' 'd() { dd if=/dev/zero of=/dev/null bs=64 count=60000 2>/dev/null; echo MEDE; }; p() { i=0; while [ $i -lt 200 ]; do /bin/busybox true; i=$((i+1)); done; echo MEDE; }; echo; p; d; p; d; p; d; p; d; p; d; sleep 1; echo LIS""TO|' 'LISTO' 2>&1 | tr -d '\r' > $2.log
echo "$2 arranque $(grep -a encontrado $2.log | grep -o '[0-9.]* s$')"; grep -a "^\[fase\|^\[vigia" $2.log | sed "s/^/$2 /"
