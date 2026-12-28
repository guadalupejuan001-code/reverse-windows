#!/bin/bash
# fases.sh BIN DIR ISO : sólo llamadas al sistema, tres veces
rm -rf $2; PROBE_FASES=1 PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether timeout 280 $1 $3 $PWD/$2 90000000000 'root@mundo-x' 'd() { dd if=/dev/zero of=/dev/null bs=64 count=100000 2>/dev/null; echo MEDE; }; dd if=/dev/urandom of=/tmp/r bs=1M count=2 2>/dev/null; n=0; while [ $n -lt 12 ]; do for j in 1 2 3 4; do (cp /tmp/r /tmp/c$j; cmp /tmp/r /tmp/c$j) & done; wait; n=$((n+1)); done 2>/dev/null; echo; d; d; d; d; sleep 1; echo LIS""TO|' 'LISTO' 2>&1 | tr -d '\r' > $2.log
echo "$2 arranque $(grep -a encontrado $2.log | grep -o '[0-9.]* s$')"; grep -a "^\[fase\|^\[vigia\|soltadas por\|generales por tipo" $2.log | sed "s/^/$2 /"
