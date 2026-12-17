#!/usr/bin/env python3
"""Run real MemoryFabric reads and contention checks; never infer Android speed."""
import argparse, collections, hashlib, json, os, pathlib, platform, random, statistics, subprocess

def main():
    p=argparse.ArgumentParser()
    p.add_argument('--output',type=pathlib.Path,required=True)
    p.add_argument('--iterations',type=int,default=60000)
    p.add_argument('--repeats',type=int,default=3)
    args=p.parse_args()
    root=pathlib.Path(__file__).resolve().parents[1]
    out=args.output.resolve();out.mkdir(parents=True,exist_ok=True)
    native=root/'deps/mundo-X/pc-android/native'
    flags=['-std=c++17','-O2','-pthread','-DMUNDO_X_PC_STATE_RAM=1',
        '-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1','-I'+str(native),
        '-I'+str(root/'deps/mundo-X/native/include')]
    compiler=os.environ.get('CXX','g++')
    commands=[]
    def run(argv):
        commands.append(argv)
        r=subprocess.run(argv,cwd=root,text=True,capture_output=True,check=True)
        return r.stdout
    version=run([compiler,'--version']).splitlines()[0]
    # Read requests of 8/16/32/64 bytes use the same 256-bit transport as APK.
    # Larger requests are multiple beats; the scalar accesses remain exact.
    read_binary=out/'ram_reads256'
    run([compiler,*flags,'-DMUNDO_X_RAM_BUS_BITS=256',str(root/'experiments/ram_bus_reads/ram_reads_bench.cpp'),'-lz','-o',str(read_binary)])
    contended={}
    for bits in (64,128,256):
        binary=out/f'ram_bus{bits}'
        run([compiler,*flags,f'-DMUNDO_X_RAM_BUS_BITS={bits}',str(root/'experiments/ram_bus256/ram_bus_bench.cpp'),'-lz','-o',str(binary)])
        contended[bits]=binary
    cases=[(fixture,size,offset,repeat) for fixture in ('dense','zero_packed8','seeded_plain','seeded_packed8')
        for size in (1,2,4,8,16,32,64) for offset in (0,3,4093) for repeat in range(args.repeats)]
    random.Random(2965129).shuffle(cases)
    rows=[]
    with (out/'reads.jsonl').open('w') as target:
        for fixture,size,offset,repeat in cases:
            argv=[str(read_binary),'--fixture',fixture,'--bytes',str(size),'--offset',str(offset),
                '--pages','64','--iterations',str(args.iterations),'--latency-samples','512']
            row=json.loads(run(argv));row['repetition']=repeat
            target.write(json.dumps(row)+'\n');target.flush();rows.append(row)
    concurrent=[]
    cases=[(bits,scenario,threads,repeat) for bits in contended
        for scenario in ('parallel_read','contended') for threads in (2,4) for repeat in range(args.repeats)]
    random.Random(2965130).shuffle(cases)
    with (out/'concurrency.jsonl').open('w') as target:
        for bits,scenario,threads,repeat in cases:
            argv=[str(contended[bits]),'--scenario',scenario,'--threads',str(threads),
                '--iterations',str(max(5000,args.iterations//4)),'--mode','same_api']
            for line in run(argv).splitlines():
                row=json.loads(line);row['repetition']=repeat
                target.write(json.dumps(row)+'\n');target.flush();concurrent.append(row)
    groups=collections.defaultdict(list)
    for r in rows:groups[r['fixture'],r['request_bytes'],r['source_offset']].append(r)
    summary=[]
    for key,group in sorted(groups.items()):
        row=dict(zip(('fixture','request_bytes','offset'),key))
        for metric in ('ns_per_operation','effective_MiB_per_second','latency_p50_ns','latency_p95_ns',
                       'payload_after_bytes','metadata_after_bytes'):
            row[metric]=statistics.median(r[metric] for r in group)
        row['all_verified']=all(r['verified'] for r in group);summary.append(row)
    metadata={'schema':'prime-diagnostic-memory-measurements-v1','host':platform.platform(),
        'machine':platform.machine(),'compiler':version,'repetitions':args.repeats,
        'read_cases':len(rows),'concurrency_cases':len(concurrent),'read_bus_bits':256,
        'transfer_bits':[64,128,256,512],'transport_variants_bits':[64,128,256],
        'atomicity':'external owner mutex across each contended logical transaction; not provided by width',
        'scope':'synthetic real MemoryFabric/EtherStateRam on host; no Android or Windows boot speed claim',
        'all_reads_verified':all(r['verified'] for r in rows),'summary':summary}
    (out/'summary.json').write_text(json.dumps(metadata,indent=2)+'\n')
    (out/'commands.json').write_text(json.dumps(commands,indent=2)+'\n')
    print(json.dumps({k:v for k,v in metadata.items() if k!='summary'}),flush=True)

if __name__=='__main__':main()
