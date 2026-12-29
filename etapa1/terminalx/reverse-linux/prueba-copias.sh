#!/bin/bash
# $1 binario, $2 carpeta, $3 iso, $4 vueltas: cuatro copias a la vez de datos al azar, comparadas; y cuánto tardan los trabajos.
# Los tiempos son de RELOJ REAL, tomados aquí fuera: el reloj del invitado se cobra por instrucciones hechas
# (enable_work_clock), así que cuando la máquina va lenta también va lento, y no sirve para medir velocidad.
rm -rf $2; PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether timeout 560 stdbuf -oL $1 $3 $2 200000000000 'root@mundo-x' 'm() { echo "MARCA $1"; }; dd if=/dev/urandom of=/tmp/r bs=1M count=2 2>/dev/null; n=0; while [ $n -lt '$4' ]; do for j in 1 2 3 4; do (cp /tmp/r /tmp/c$j; cmp /tmp/r /tmp/c$j && echo BIEN$j) & done; wait; n=$((n+1)); done; for k in 1 2 3; do m inicio; i=0; while [ $i -lt 300 ]; do /bin/busybox true; i=$((i+1)); done; m programas300; i=0; while [ $i -lt 500 ]; do (true); i=$((i+1)); done; m fork500; dd if=/dev/zero of=/dev/null bs=64 count=100000 2>/dev/null; m llamadas200mil; dd if=/tmp/r of=/tmp/c1 bs=512 2>/dev/null; m copiar2MB; i=0; while [ $i -lt 10000 ]; do i=$((i+1)); done; m bucle10mil; done; echo LIS""TO|' 'LISTO' 2>&1 | python3 -u -c '
import sys,time,re,collections
T=collections.OrderedDict(); prev=time.time(); out=open(sys.argv[1],"w")
for l in iter(sys.stdin.buffer.readline,b""):
  s=l.decode(errors="replace").replace("\r",""); out.write(s); m=re.match(r"^MARCA (\w+)$",s.strip())
  if m:
    n=time.time()
    if m[1]!="inicio": T.setdefault(m[1],[]).append(n-prev)
    prev=n
print("REAL "+"  ".join(k+" "+"/".join("%.2f"%x for x in v) for k,v in T.items()))
' $2.txt
echo "copias bien $(grep -ac '^BIEN[1-4]$' $2.txt) de $((4*$4)); distintas: $(grep -ac 'differ' $2.txt)"; grep -a "^error" $2.txt | cut -c1-150; echo "arranque $(grep -a encontrado $2.txt | grep -o '[0-9.]* s$')"
