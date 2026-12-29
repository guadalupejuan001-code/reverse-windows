#!/bin/bash
# perfil2.sh BIN DIR ISO : como fases.sh, con los contadores del chip cada medio segundo y la hora de cada MEDE
rm -rf $2
ev() { perf stat -a -I 500 -x, -e "$1" -o $2 -- sleep 400 & }
P=$(ls /usr/lib/linux-tools-*/perf | tail -1); export PATH=$(dirname $P):$PATH
export PROBE_FASES=1 PROBE_CORES=8 PROBE_LAPLACE=act PROBE_BRANCHES=prepare PROBE_IDENTITY=4 PROBE_OPTICAL=ether
date +%s.%N > $2.t0
timeout 280 perf stat -I 500 -x, -o $2.pmu -e cycles,instructions,r01,r02,r05,r2d,r34,r35,r10,r17,r16,r37,r36,r23,r24,task-clock,page-faults,context-switches,cpu-migrations \
 stdbuf -oL $1 $3 $PWD/$2 90000000000 'root@mundo-x' 'f() { i=0; while [ $i -lt $1 ]; do (true); i=$((i+1)); done; }; echo; f 300; echo MEDE; f 1000; echo MEDE; i=0; while [ $i -lt 300 ]; do /bin/busybox true; i=$((i+1)); done; echo MEDE; dd if=/dev/zero of=/dev/null bs=64 count=100000 2>/dev/null; echo MEDE; i=0; while [ $i -lt 20000 ]; do i=$((i+1)); done; echo MEDE; sleep 1; echo LIS""TO|' 'LISTO' 2>&1 | python3 -u -c '
import sys,time
for l in iter(sys.stdin.buffer.readline,b""):
  s=l.decode(errors="replace").replace("\r","")
  if s.startswith("MEDE"): s="MEDE %.2f\n"%time.time()
  sys.stdout.write(s)' > $2.log
python3 - $2 <<'P'
import sys,re,collections
n=sys.argv[1]; t0=float(open(n+'.t0').read()); T=[float(x) for x in re.findall(r'^MEDE ([\d.]+)$',open(n+'.log',errors='replace').read(),re.M)]
F=re.findall(r'\[fase \d\] s ([\d.]+)',open(n+'.log',errors='replace').read()); print(n,'fases',' '.join('%.2f'%float(x) for x in F))
W=[l.split() for l in open('testigo.txt') if len(l.split())==10]
C=[]
for l in open(n+'.pmu'):
  p=l.strip().split(',')
  if len(p)>5:
    try: C.append((t0+float(p[0]),p[3],float(p[1])))
    except ValueError: pass
name={'r01':'L1I_falla','r02':'TLBI_falla','r05':'TLBD_falla','r2d':'TLB2_falla','r34':'camina_D','r35':'camina_I','r10':'salto_malo','r17':'L2_falla','r16':'L2_pide','r37':'LL_falla','r36':'LL_pide','r23':'para_frente','r24':'para_atras'}
for i in range(len(T)-1):
  a,b=T[i],T[i+1]; d=collections.Counter()
  for t,k,v in C:
    if a<t<=b: d[k]+=v
  I=d.get('instructions',0) or 1; tk=d.get('task-clock',0)
  w=[x for x in W if a<float(x[0])<=b]
  avg=lambda j: sum(float(x[j]) for x in w)/len(w) if w else 0
  print(n,'fase',i,'s %.2f'%(b-a),'Minstr %.0f'%(I/1e6),'ipc %.2f'%(I/(d.get('cycles',0) or 1)),'GHz %.2f'%(d.get('cycles',0)/1e9/(tk/1e3) if tk else 0),' '.join('%s %.2f'%(name[k],d.get(k,0)*1000/I) for k in name),'| cambios %d mudanzas %d faltas %d'%(d['context-switches'],d['cpu-migrations'],d['page-faults']),'| testigo cuenta %.3f 1M %.1f 24M %.1f 128M %.1f'%(avg(2),avg(5),avg(7),avg(9)))
P
