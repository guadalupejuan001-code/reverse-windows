"""Build test-only EFI media. No OS files or downloads."""
import pathlib,struct,subprocess,uuid,zlib,sys,tempfile
from pathlib import Path
S=Path(__file__).resolve().parent
out=Path(sys.argv[1]).resolve()
out.mkdir(exist_ok=True,parents=True)
tmp=tempfile.TemporaryDirectory()
D=Path(tmp.name)
def app(mode):
    source='acpi.c' if mode in ('RESET_PROBE','POWER_PROBE') else 'efi.c'
    if mode in ('SMP_PROBE','RAM_PROBE'): source='smp.c'
    subprocess.run(['gcc','-std=c11','-Os','-ffreestanding','-fno-builtin','-fno-asynchronous-unwind-tables','-fno-stack-protector','-fshort-wchar','-mno-red-zone','-mabi=ms','-fpie','-fno-ident','-I.', '-D'+mode,'-c',S/source,'-o','fw.o'],check=True,cwd=D)
    subprocess.run(['ld','-mi386pep','--no-insert-timestamp','--subsystem','10','--image-base','0x1000000','--entry','efi_main','-s','fw.o','-o','fw.efi'],check=True,cwd=D)
    return (D/'fw.efi').read_bytes()
def fat(pe,n,vendor=False):
    b=bytearray(n*512)
    fs=(n*3+1023)//1024
    b[:11]=b'\xeb\x3c\x90PC TEST '
    struct.pack_into('<HBHBHHBHHH',b,11,512,1,1,1,16,n,248,fs,32,64)
    b[510:515]=b'\x55\xaa\xf8\xff\xff'
    def entry(sector,name,attr,c,size):
        struct.pack_into('<11sB14xHI',b,sector*512,name,attr,c,size)
    entry(fs+1,b'EFI        ',16,2,0)
    entry(fs+2,b'PRIME      ' if vendor else b'BOOT       ',16,3,0)
    entry(fs+3,b'PROBE   EFI' if vendor else b'BOOTX64 EFI',32,4,len(pe))
    end=4+(len(pe)+511)//512
    assert fs+end<=n
    for c in range(2,end):
        o=512+(c*3)//2
        v=4095 if c<4 or c+1==end else c+1
        v=(int.from_bytes(b[o:o+2],'little') | (v<<((c&1)*4)))
        b[o:o+2]=v.to_bytes(2,'little')
    o=(fs+4)*512
    b[o:o+len(pe)]=pe
    return b
def guid(s): return uuid.UUID(s).bytes_le
def gpt(pe,vendor=False):
    n=3906250000
    t=bytearray(16384)
    t[:16]=guid('c12a7328-f81f-11d2-ba4b-00a0c93ec93b')
    t[16:32]=guid('9e879553-b571-4605-92ca-ce602c9e0508')
    struct.pack_into('<QQ',t,32,2048,2048+127)
    def header(a,b,lba):
        h=bytearray(512)
        struct.pack_into('<8sIIII4Q16sQIII',h,0,b'EFI PART',65536,92,0,0,a,b,34,n-34,guid('412af206-3393-4793-85d5-968109044785'),lba,128,128,zlib.crc32(t))
        struct.pack_into('<I',h,16,zlib.crc32(h[:92]))
        return h
    m=bytearray(512)
    struct.pack_into('<B3sB3sII',m,446,0,b'\0\2\0',238,b'\xff'*3,1,n-1)
    m[510:]=b'\x55\xaa'
    return [(2048,fat(pe,128,vendor)),(n-33,t+header(n-1,1,n-33)),(0,m+header(1,n-1,2)+t)]
def iso(pe,path):
    b=bytearray(1024*2048)
    def put(s,o,v):
        p=s*2048+o
        b[p:p+len(v)]=v
    def dual(n,size=4): return n.to_bytes(size,'little')+n.to_bytes(size,'big')
    def rec(lba,name=b'\x00',size=2048,directory=True):
        n=33+len(name)+(len(name)%2==0)
        return bytes([n,0])+dual(lba)+dual(size)+bytes([126,12,12,1,0,0,0,2 if directory else 0,0,0])+dual(1,2)+bytes([len(name)])+name+b'\0'*(n-33-len(name))
    for s,typ in ((16,1),(17,0),(18,255)): put(s,0,bytes([typ])+b'CD001\1')
    put(16,40,b'PRIME_TEST'.ljust(32));put(16,80,dual(1024))
    put(16,120,dual(1,2)*2+dual(2048,2));put(16,156,rec(20));put(16,881,b'\1')
    put(17,7,b'EL TORITO SPECIFICATION');put(17,71,struct.pack('<I',19))
    cat=bytearray(64)
    cat[0:2]=b'\1\xef';cat[30:33]=b'\x55\xaa\x88'
    struct.pack_into('<H',cat,28,(-sum(struct.unpack('<16H',cat[:32])))&65535)
    struct.pack_into('<HI',cat,38,2048,32)
    put(19,0,cat)
    for s,item in ((20,rec(21,b'EFI')),(21,rec(22,b'BOOT')),(22,rec(600,b'BOOTX64.EFI;1',len(pe),False))):
        put(s,0,rec(s)+rec(max(s-1,20),b'\1')+item)
    put(32,0,fat(pe,2048));put(600,0,pe)
    path.write_bytes(b)
iso(app('READ_ONLY'),out/'PLACA.ISO')
def install(vendor):
    with (D/'sectors.h').open('w') as f:
        if vendor:
            # Active EFI_LOAD_OPTION for a nonstandard path with a GPT HD() node.
            desc='Test\0'.encode('utf-16le')
            path='\\EFI\\PRIME\\PROBE.EFI\0'.encode('utf-16le')
            hd=struct.pack('<BBHIQQ16sBB',4,1,42,1,2048,128,guid('9e879553-b571-4605-92ca-ce602c9e0508'),2,2)
            nodes=hd+struct.pack('<BBH',4,4,4+len(path))+path+bytes([127,255,4,0])
            data=struct.pack('<IH',1,len(nodes))+desc+nodes
            print('#define VENDOR 1',file=f)
            print('static const u8 option[]={'+','.join(map(str,data))+'};',file=f)
        sections=gpt(app('SECOND'),vendor)
        for i,(lba,b) in enumerate(sections):
            print('static const u8 data%d[]={'%i+','.join(map(str,b))+'};',file=f)
        print('static const struct {u64 lba,size;const u8 *data;} parts[]={',file=f)
        for i,(lba,b) in enumerate(sections): print('{%dULL,%dULL,data%d},'%(lba,len(b),i),file=f)
        print('};',file=f)
    return app('INSTALL')
iso(install(False),out/'scratch.iso')
pe=install(True)
iso(pe,out/'vendor.iso')
# Put the x64 loader only inside the El Torito ESP.
disc=bytearray((out/'vendor.iso').read_bytes())
disc[22*2048+68:23*2048]=bytes(2048-68)
disc[600*2048:600*2048+len(pe)]=bytes(len(pe))
(out/'torito.iso').write_bytes(disc)
# Add a real hybrid GPT whose second partition is the embedded FAT.
n=len(disc)//512
entries=bytearray(16384)
entries[128:144]=guid('c12a7328-f81f-11d2-ba4b-00a0c93ec93b')
entries[144:160]=guid('25cbcd5a-2303-4db5-afbe-90771d8e7a8d')
struct.pack_into('<QQ',entries,160,128,128+2047)
disc[450]=238
struct.pack_into('<II',disc,454,1,n-1)
disc[510:512]=bytes([85,170])
for current,other,lba in [(1,n-1,2),(n-1,1,n-33)]:
    h=bytearray(512)
    struct.pack_into('<8sIIII4Q16sQIII',h,0,b'EFI PART',65536,92,0,0,current,other,34,n-34,guid('2a0915ed-2ae7-476f-8b6a-91fba15443ca'),lba,128,128,zlib.crc32(entries))
    struct.pack_into('<I',h,16,zlib.crc32(h[:92]))
    disc[512*current:512*(current+1)]=h
    disc[512*lba:512*(lba+32)]=entries
(out/'hybrid.iso').write_bytes(disc)

iso(app('RESET_PROBE'),out/'acpi-reset.iso')
iso(app('POWER_PROBE'),out/'acpi-power.iso')

# Independent register oracle for the guest's 16 lanes.
rounds=32768
def result(x):
    for i in range(rounds):
        x=(x*1664525+1013904223)&0xffffffff
        x=((x>>9)|(x<<23))&0xffffffff
    return x
(D/'answers.h').write_text('#define ROUNDS '+str(rounds)+'\nstatic const u32 expected[]={'+','.join(str(result(i))+'U' for i in range(16))+'};\n')
iso(app('SMP_PROBE'),out/'smp.iso')

# Same AP boot and barriers, one dependent stream per CPU. The guest checks
# both the recurrence and the words it wrote. The CPU never sees an oracle.
rounds=4096
def ram_result(x):
    for _ in range(rounds):
        x=((x*1103515245+12345)^0x45d9f3b)&0xffffffff
    return x
(D/'answers.h').write_text('#define ROUNDS '+str(rounds)+'\nstatic const u32 expected[]={'+','.join(str(ram_result(i))+'U' for i in range(16))+'};\n')
iso(app('RAM_PROBE'),out/'ram.iso')
