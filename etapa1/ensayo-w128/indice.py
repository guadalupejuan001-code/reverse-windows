"""Compara los recursos WIM de una ISO de solo lectura. No exporta sus datos."""
import ctypes as ct, ctypes.util, hashlib, json, os, struct, sys
from pathlib import Path
import tempfile, subprocess, shutil, time

tmp=Path(os.environ["RUNNER_TEMP"])
out=tmp/"registro"
iso=tmp/"Win10_22H2_Spanish_Mexico_x64v1.iso"
def hexdigest(b):return hashlib.sha256(b).hexdigest()
def bind(lib,n,ret,*args):
    f=getattr(lib,n);f.restype=ret;f.argtypes=list(args);return f
ptr,num,siz,off=ct.c_void_p,ct.c_int,ct.c_size_t,ct.c_int64
wim=ct.CDLL(ctypes.util.find_library("wim") or "libwim.so")
start=bind(wim,'wimlib_create_decompressor',num,num,siz,ct.POINTER(ptr))
decode=bind(wim,'wimlib_decompress',num,ptr,siz,ptr,siz,ptr)
end=bind(wim,'wimlib_free_decompressor',None,ptr)
motors={}
h=ct.CDLL(str(tmp/"tr.so"))
hash64=bind(h,'sum64',ct.c_uint64,ptr,siz)
index=(tmp/'ref.dat').open('wb')
def read_udf(filename):
    udf=ct.CDLL(ctypes.util.find_library("udfread") or "libudfread.so.0")
    drv=bind(udf,"udfread_init",ptr)()
    assert drv
    try:
        if bind(udf,"udfread_open",num,ptr,ct.c_char_p)(drv,os.fsencode(iso))<0:
            raise OSError("No se pudo leer UDF")
        lookup=bind(udf,"udfread_file_open",ptr,ptr,ct.c_char_p)
        for path in [f"/sources/{filename}",f"/SOURCES/{filename.upper()}",f"sources/{filename}"]:
            f=lookup(drv,path.encode())
            if f:break
        if not f:raise FileNotFoundError(filename)
        length=bind(udf,"udfread_file_size",off,ptr)(f)
        seek=bind(udf,"udfread_file_seek",off,ptr,off,num)
        read=bind(udf,"udfread_file_read",ct.c_ssize_t,ptr,ptr,siz)
        def get(at,n):
            assert 0<=n<=128<<20 and at>=0 and at+n<=length
            if seek(f,at,0)!=at:raise OSError("Posición UDF")
            b=ct.create_string_buffer(n)
            if read(f,b,n)!=n:raise OSError("Lectura UDF")
            return b.raw
        try:verify(filename,length,get)
        finally:bind(udf,"udfread_file_close",None,ptr)(f)
    finally:bind(udf,"udfread_close",None,ptr)(drv)

def from_file(filename):
    tool=shutil.which("7zz") or shutil.which("7z")
    with tempfile.TemporaryFile(dir=tmp) as data:
        subprocess.run([tool,"x","-so","-tudf","-ssc-",str(iso),f"sources/{filename}"],stdout=data,check=True)
        length=data.tell()
        def get(at,n):
            assert 0<=n<=128<<20 and at>=0 and at+n<=length
            data.seek(at);b=data.read(n);assert len(b)==n;return b
        verify(filename,length,get)

def descriptor(buf,i):
    size,offset,original=struct.unpack_from("<QQQ",buf,i)
    return size&((1<<56)-1),size>>56,offset,original

def verify(filename,length,get):
    header=get(0,208)
    assert header[:8]==b'MSWIM\0\0\0'
    version,flags,chunk_size=struct.unpack_from("<III",header,12)
    print(filename,length,hex(version),hex(flags),chunk_size,flush=True)
    codec={0x20000:1,0x40000:2,0x80000:3}[flags & 0xe0000]
    assert chunk_size==32768 and codec in (1,2)
    tb,tflags,to,unpacked=descriptor(header,48)
    assert not tflags & 4 and tb==unpacked and tb%50==0
    table=get(to,tb)
    entries=sorted([(at,size,mode,total,table[i+30:i+50]) for i in range(0,tb,50)
                    for size,mode,at,total in [descriptor(table,i)] if total and not mode&1])
    stats=dict(name=filename,bytes=length,format={1:"XPRESS",2:"LZX"}[codec],chunk=chunk_size,resources=len(entries),
               compressed=0,uncompressed=0,input_bytes=0,output_bytes=0,original_bytes=0,sha1_checked=0,
               versions={v:dict(matches=0,declined=0,mismatch=0) for v in motors})
    ctx=ptr()
    assert start(codec,chunk_size,ct.byref(ctx))==0
    ref=ct.create_string_buffer(chunk_size)
    buf=ct.create_string_buffer(chunk_size)
    picked=[];digests=set();cases=[]
    timer=time.monotonic()
    for at,size,mode,total,digest in entries:
        assert not mode&16 and at+size<=length
        h=hashlib.sha1()
        if not mode&4:
            assert size==total
            for pos in range(0,total,1<<20):h.update(get(at+pos,min(1<<20,total-pos)))
            stats["uncompressed"]+=(total+chunk_size-1)//chunk_size
        else:
            count=(total+chunk_size-1)//chunk_size
            width=4 if total<=0xffffffff else 8
            prefix=width*(count-1)
            cuts=[0,*struct.unpack("<"+str(count-1)+("I" if width==4 else "Q"),get(at,prefix) if prefix else b''),size-prefix]
            for k,(a,b) in enumerate(zip(cuts,cuts[1:])):
                n=min(chunk_size,total-k*chunk_size)
                assert 0<b-a<=n and b<=size-prefix
                src=get(at+prefix+a,b-a)
                if len(src)==n:
                    stats["uncompressed"]+=1;h.update(src);continue
                assert decode(src,len(src),ref,n,ctx)==0
                raw=ref.raw[:n]
                if len(src)>=16:index.write(struct.pack("<8sQQII",src[:8],hash64(src,len(src)),hash64(raw,len(raw)),len(src),n))
                h.update(raw)
                for v,fn in motors.items():
                    ct.memset(buf,0xA5,n)
                    ok=fn(codec,src,len(src),buf,n)
                    result="declined" if not ok else "matches" if buf.raw[:n]==raw else "mismatch"
                    stats["versions"][v][result]+=1
                    if result!="matches" and result not in stats:
                        stats[result]=dict(offset=at+prefix+a,compressed=len(src),expected=n,sha256=hexdigest(src),revision=v)
                stats["compressed"]+=1
                stats["input_bytes"]+=len(src)
                stats["output_bytes"]+=n
                if len(cases)<12 and n==chunk_size and not mode&2 and hexdigest(src) not in digests:
                    digests.add(hexdigest(src))
                    picked.append(dict(at=at+prefix+a,bytes=len(src),sha256=hexdigest(src),output_sha256=hexdigest(raw)))
                    cases.append(struct.pack('<III',codec,n,len(src))+raw+src)
        assert h.digest()==digest,(at,size,total)
        stats["sha1_checked"]+=1;stats["original_bytes"]+=total
        if time.monotonic()-timer>=40:
            print(filename,stats,flush=True);timer=time.monotonic()
    end(ctx)
    assert len(cases)==12 and stats["resources"]==stats["sha1_checked"]
    print(filename,stats,flush=True)
    stats["samples"]=picked
    (out/(filename+".json")).write_text(json.dumps(stats,indent=2))
    (tmp/(filename+".bin")).write_bytes(struct.pack('<I',len(cases))+b''.join(cases))

for name in ["boot.wim"]:
    try:read_udf(name)
    except (OSError,AttributeError) as e:
        print(e,"Reintento con 7-Zip",flush=True)
        from_file(name)

index.close()
