import collections,re,sys
T=collections.Counter(); A=collections.defaultdict(collections.Counter); P=collections.Counter(); n=0
for b in open(sys.argv[1],errors='replace').read().split('\n\n'):
  L=[x.strip() for x in b.split('\n') if x.strip()]
  if len(L)<2: continue
  s=[]
  for x in L[1:]:
    f=re.sub(r'^[0-9a-f]+ ','',x); jit='mundo-x-jit' in f
    s.append('NATIVO' if jit else re.sub(r'\+0x.*| \(/.*','',re.sub(r'\(.*','',f)).replace('cosmic_pc::','').replace('reverse_windows::','')[:70])
  n+=1; j=' '.join(s)
  m='carril' if 'run_ram_lane' in j else 'bus-sec' if 'run_secondary' in j else 'bus-bsp' if 'run_bsp' in j else 'resto'
  m+=':tramo' if 'try_mundo_x_block' in j or 'NATIVO' in j else ':paso' if 'step_observed' in j or 'Cpu::step' in j else ':otro'
  if 'mxj_fill' in j or 'mxn_fill' in j: P['buscar pagina (mxn_fill)']+=1
  if 'mx_rep' in j: P['mx_rep']+=1
  if 'mxn_enter' in j: P['mxn_enter']+=1
  if 'mxj_region_of' in j: P['region_of']+=1
  if 'translate' in j: P['translate']+=1
  if '_Unwind' in j or 'cxa_throw' in j: P['excepciones']+=1
  if 'mx_decode' in j: P['leer tramos']+=1
  if 'interrupt' in j or 'deliver' in j: P['interrupciones']+=1
  T[m]+=1; A[m][s[0]]+=1
print('muestras',n)
for k,c in P.most_common(): print('INC %5.1f%% %s'%(100*c/n,k))
for m,c in T.most_common():
  print('%5.1f%% %s'%(100*c/n,m))
  for f,d in A[m].most_common(22):
    if d/n>.004: print('        %5.1f%% %s'%(100*d/n,f))
