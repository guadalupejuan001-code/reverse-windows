"""Run the two validated loops in the SAME EFI session, with different counts and addresses."""
from pathlib import Path
import hashlib, json, os, re, shutil, subprocess, sys, tempfile

tests=Path(__file__).resolve().parents[1]/'pc/tests'
sys.dont_write_bytecode=True
sys.path.insert(0,str(tests))
import verify

def answer(x):
    for phase in range(6):
        for _ in range(4096+phase):
            x=(x*1664525+1013904223)&0xffffffff
            x=((x>>9)|(x<<23))&0xffffffff
        for _ in range(2048+phase):
            x=((x*1103515245+12345)^0x45d9f3b)&0xffffffff
    return x

def guest(path):
    src=(tests/'smp.c').read_text()
    head,both=src.split('#ifdef RAM_PROBE')
    ram,both=both.split('#else')
    registers,tail=both.split('#endif')
    # Separate words in each CPU's own 4 KiB page. The guest validates each
    # committed value, then compares the resulting chain with a Python oracle.
    mem=ram.replace('4096ULL);','4096ULL+phase*64ULL);')
    assert 'phase*64ULL' in mem
    code=head+'for(unsigned phase=0;phase<6;++phase){\ncount=4096+phase;'+registers
    code+='count=2048+phase;'+mem+'}\n'+tail
    with tempfile.TemporaryDirectory() as folder:
        d=Path(folder)
        (d/'smp.c').write_text(code)
        shutil.copyfile(tests/'acpi.c',d/'acpi.c')
        generator=(tests/'media.py').read_text().split("iso(app('READ_ONLY')")[0]
        generator+="(D/'answers.h').write_text("+repr('#define ROUNDS 0\nstatic const u32 expected[]={'+','.join(str(answer(i))+'U' for i in range(16))+'};\n')+")\n"
        (d/'media.py').write_text(generator+"iso(app('RAM_PROBE'),out/'mixed.iso')\n")
        subprocess.run([sys.executable,d/'media.py',path],check=True)

def main():
    exe,output=(Path(x).resolve() for x in sys.argv[1:])
    output.mkdir()
    guest(output)
    media=output/'mixed.iso'
    print('MIXED_ISO_SHA256',hashlib.sha256(media.read_bytes()).hexdigest())
    runs=output/'runs'
    result=subprocess.run([exe,runs,media,'3'],text=True,capture_output=True,check=True,timeout=180,
        env=dict(os.environ,EGL_PLATFORM='surfaceless',LIBGL_ALWAYS_SOFTWARE='1'))
    (output/'tiempo.log').write_text(result.stdout)
    ids=set()
    for line in result.stdout.splitlines():
        m=re.fullmatch(r'(base|threads|adaptive|fixed|circuit)([012]) limit=(\d+) us=(\d+) steps=(\d+) serial=PC_SMP_START PC_SMP_OK',line)
        assert m,line
        mode,idx,workers,us,steps=m.groups()
        assert (mode,idx) not in ids
        ids.add((mode,idx))
        run=json.loads((runs/(mode+idx+'.json')).read_text())
        verify.smp(run,mode!='base')
        assert run['cpu_topology']['host_workers_capacity']==int(workers)
        c=run['laplace_circuit']
        if mode in ('fixed','circuit'):
            assert c['register_steps']>0 and c['memory_steps']>0
            assert 0<c['feedback_loads']<=c['folded_stores']<=16*sum(2048+i for i in range(6))
        print(mode+idx,steps,c['register_steps'],c['memory_steps'],c['feedback_loads'])
    assert len(ids)==15
    print('MIXED_EFI_PASS boots=15 cpus=16 phases=6')
if __name__=='__main__':main()
