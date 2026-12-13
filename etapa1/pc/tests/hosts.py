"""Check guest-observed completion for every trial, then report raw host timings."""
from pathlib import Path
from statistics import median
import re,json,sys
import verify

root=Path(sys.argv[1])
N=int(sys.argv[2])
rows={mode:[] for mode in ('base','threads','adaptive','fixed','circuit')}
for line in (root/'tiempo.log').read_text().splitlines():
    m=re.fullmatch(r'(base|threads|adaptive|fixed|circuit)(\d+) limit=(\d+) us=(\d+) steps=(\d+) serial=PC_SMP_START PC_SMP_OK',line)
    assert m,line
    mode,number,limit,us,steps=m.groups()
    assert int(number)==len(rows[mode])
    run=json.loads((root/(mode+number+'.json')).read_text())
    verify.smp(run,mode!='base')
    t=run['cpu_topology']
    assert int(limit)==t['host_workers_capacity']
    if mode in ('base','threads'):
        assert not t['bus_backoff_rounds'] and not t['laplace_private_steps']
    else:
        assert 0 <= t['laplace_private_steps'] <= t['worker_private_steps']
        assert t['laplace_private_conflicts']==0
    circuit=run['laplace_circuit']
    field='memory_steps' if len(sys.argv)>3 and sys.argv[3]=='ram' else 'register_steps'
    if mode in ('fixed','circuit'):
        assert 0<circuit['cpus']<=16 and 0<circuit[field]<int(steps)
        if field=='memory_steps': assert 0<circuit['feedback_loads']<=circuit['folded_stores']<=4096*16
        if mode=='fixed': assert not circuit['decisions'] and not circuit['reduced']
        if circuit['decisions']: assert 2<=circuit['last_width']<=int(limit)
    else:
        assert not any(circuit.values())
    rows[mode].append({'circuit':circuit,'us':int(us),'steps':int(steps),**{k:t[k] for k in (
        'started','host_workers_capacity','host_workers_peak_dispatch','multi_worker_dispatches',
        'multi_worker_guest_steps','worker_private_steps','laplace_private_steps','laplace_private_conflicts','parallel_register_steps','parallel_ram_steps',
        'phase_ether_arm64_steps','bus_backoff_rounds','pause_yields','sampled_bus_wait_ns')}})
assert all(len(vals)==N for vals in rows.values())
if field=='register_steps' and rows['adaptive'][0]['host_workers_capacity']>1:
    assert any(r['laplace_private_steps']>0 for r in rows['adaptive'])
medians={k:median(r['us'] for r in vals) for k,vals in rows.items()}
print('HOST_COMPARE_PASS',medians)
(root/'medidas.json').write_text(json.dumps(dict(median_us=medians,measurements=rows),indent=2)+'\n')
