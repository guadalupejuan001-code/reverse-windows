import json,sys,collections as co
x=json.load(open(sys.argv[1]))['last_machine_diagnostic']
f=x['flight_recorder']['events']
g=co.defaultdict(list)
for e in f:
 if e['kind']=='cpu_sample':g[e['monotonic_ns']].append(e)
print('capturas',len(g),'completas',sum(len(es)==16 for es in g.values()))
c=co.Counter();p=co.Counter();t=co.Counter()
for _,es in g.items():
 v=co.Counter((e['rip'],e['next_instruction_hex']) for e in es if not e['halted'])
 t[sum(v.values())]+=1
 for k,n in v.items():
  if n>1:c[k]+=1
  p[k]+=n
print('activos',t,'grupos compartidos',sum(c.values()))
print('coincidencias',c.most_common(16))
print('frecuencias',p.most_common(10))
print({k:v for k,v in x['cpu_topology'].items() if 'joint' in k or k in ['started','logical_processors']})
