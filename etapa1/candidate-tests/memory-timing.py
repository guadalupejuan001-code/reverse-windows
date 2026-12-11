import io,json,os,platform,statistics,subprocess,sys,tarfile,tempfile
from pathlib import Path
here=Path(__file__).resolve().parent
repo=Path(os.environ['RUNNER_TEMP'])/'laplace-v11/Fuentes/Prime/deps/mundo-X'
revs={'112':'d56e456fe565475ae7b4fa842e57edcc28eea4b9','candidate':'fad544b24e3cae7551614ea465abae474d37a6fd'}
assert platform.machine()=='aarch64'
assert subprocess.check_output(['git','-C',repo,'rev-parse','HEAD'],text=True).strip()==revs['candidate']
cpu=min(os.sched_getaffinity(0));os.sched_setaffinity(0,{cpu})
flags=['-O2','-std=c++17','-frounding-math','-pthread','-DMUNDO_X_PC_STATE_RAM=1','-DMUNDO_X_RAM_BUS_BITS=512','-DMUNDO_X_RAM_BUS512_BULK=1']
points=[]
with tempfile.TemporaryDirectory() as tmp:
    base=Path(tmp)
    for name,ref in revs.items():
        archive=subprocess.check_output(['git','-C',repo,'archive',ref,'pc-android/native','native/include'])
        tree=base/(name+'-source')
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:tar.extractall(tree,filter='data')
        subprocess.run(['c++',*flags,'-I'+str(tree),'-I'+str(tree/'native/include'),here/'memory-timing.cpp','-lz','-o',base/name],check=True)
    for i in range(13):
        for offset in ([0,3] if i%2 else [3,0]):
            data={}
            for label in (['112','candidate'] if i%2 else ['candidate','112']):
                data[label]=json.loads(subprocess.check_output([base/label,str(offset),str(i%2)],text=True))
            old,new=data['112'],data['candidate']
            assert old['state']==new['state'] and old['retired']==new['retired']==524289
            assert (offset>0 and old['governed']==0 or offset==0 and old['governed']>0) and new['governed']>0, data
            if i:points.append({'pair':i,'offset':offset,'versions':data})
summary=[]
for offset in (0,3):
    rows=[p['versions'] for p in points if p['offset']==offset]
    ratios=[100*(r['candidate']['scan_ns']/r['112']['scan_ns']-1) for r in rows]
    qs=statistics.quantiles(ratios,n=10,method='inclusive')
    summary.append({'offset':offset,'median_paired_time_change_pct':statistics.median(ratios),'p10_pct':qs[0],'p90_pct':qs[8],
                    'median_ns':{k:statistics.median(r[k]['scan_ns'] for r in rows) for k in revs}})
print(summary)
Path(sys.argv[1]).write_text(json.dumps({'revisions':revs,'scope':'direct memory law against individual steps on one MiB of dense memory','pinned_core':cpu,'compiler':subprocess.check_output(['c++','--version'],text=True).splitlines()[0],'flags':flags,'pairs':12,'summary':summary,'raw':points},separators=(',',':'))+'\n')
