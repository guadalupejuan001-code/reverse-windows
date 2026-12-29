#!/bin/bash
# fases.sh BIN DIR ISO : calienta 300 fork; mide 1000 fork, 300 programas, 100000 llamadas, un bucle de shell
rm -rf $2; PROBE_FASES=1 PROBE_CORES=${NC:-1} PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether timeout 280 $1 $3 $PWD/$2 90000000000 'root@mundo-x' 'f() { i=0; while [ $i -lt $1 ]; do (true); i=$((i+1)); done; }; echo; f 300; echo MEDE; f 1000; echo MEDE; i=0; while [ $i -lt 300 ]; do /bin/busybox true; i=$((i+1)); done; echo MEDE; dd if=/dev/zero of=/dev/null bs=64 count=100000 2>/dev/null; echo MEDE; i=0; while [ $i -lt 20000 ]; do i=$((i+1)); done; echo MEDE; sleep 1; echo LIS""TO|' 'LISTO' 2>&1 | tr -d '\r' > $2.log
echo "$2 arranque $(grep -a encontrado $2.log | grep -o '[0-9.]* s$')"; grep -a "^\[fase\|^\[pt\]" $2.log | sed "s/^/$2 /"
echo "$2 fases $(grep -a -o "^\[fase [0-9]\] s [0-9.]*" $2.log | awk "{printf \"%.2f \",\$4}")"; grep -a "laplace-tarda" $2.log | sort -k2 -rn | head -4 | sed "s/^/$2 /"
