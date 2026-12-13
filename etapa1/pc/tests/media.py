"""Build test-only EFI media. No OS files or downloads."""
import pathlib,struct,subprocess,uuid,zlib,sys,tempfile
from pathlib import Path
S=Path(__file__).resolve().parent
out=Path(sys.argv[1]).resolve()
out.mkdir(exist_ok=True,parents=True)
tmp=tempfile.TemporaryDirectory()
D=Path(tmp.name)
def app(mode):
    subprocess.run(['gcc','-std=c11','-Os','-ffreestanding','-fno-builtin','-fno-asynchronous-unwind-tables','-fno-stack-protector','-fshort-wchar','-mno-red-zone','-mabi=ms','-fpie','-fno-ident','-I.', '-D'+mode,'-c',S/'efi.c','-o','fw.o'],check=True,cwd=D)
    subprocess.run(['ld','-mi386pep','--no-insert-timestamp','--subsystem','10','--image-base','0x1000000','--entry','efi_main','-s','fw.o','-o','fw.efi'],check=True,cwd=D)
    return (D/'fw.efi').read_bytes()
def fat(pe,n):
    b=bytearray(n*512)
    fs=(n*3+1023)//1024
    b[:11]=b'\xeb\x3c\x90PC TEST '
    struct.pack_into('<HBHBHHBHHH',b,11,512,1,1,1,16,n,248,fs,32,64)
    b[510:515]=b'\x55\xaa\xf8\xff\xff'
    def entry(sector,name,attr,c,size):
        struct.pack_into('<11sB14xHI',b,sector*512,name,attr,c,size)
    entry(fs+1,b'EFI        ',16,2,0)
    entry(fs+2,b'BOOT       ',16,3,0)
    entry(fs+3,b'BOOTX64 EFI',32,4,len(pe))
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
def gpt(pe):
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
    return [(2048,fat(pe,128)),(n-33,t+header(n-1,1,n-33)),(0,m+header(1,n-1,2)+t)]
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
with (D/'sectors.h').open('w') as f:
    sections=gpt(app('SECOND'))
    for i,(lba,b) in enumerate(sections):
        print('static const u8 data%d[]={'%i+','.join(map(str,b))+'};',file=f)
    print('static const struct {u64 lba,size;const u8 *data;} parts[]={',file=f)
    for i,(lba,b) in enumerate(sections): print('{%dULL,%dULL,data%d},'%(lba,len(b),i),file=f)
    print('};',file=f)
iso(app('INSTALL'),out/'scratch.iso')
