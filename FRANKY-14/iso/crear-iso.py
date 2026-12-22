#!/usr/bin/env python3
"""Crea RDL v12 Puerto Corsario en un archivo nuevo con Python 3.9 o posterior."""
import argparse, hashlib, io, os, shutil, struct, sys, tempfile, zlib
from pathlib import Path
ISO = 'RDL-v12-Corsario-14.iso'
ORIGINAL = '548315011f7a4c2b77756a012ebeb3e9f514b703b54a9ae5dcc41dcff103f3f4'
PUERTO = '4c257135c61243f3a41e6e23b2251f919563c7f09023e599f04c9beafd052549'
UPDATE = 'accfabc0b564a986d4d14d7a1275c2798013bd691056148e7a8c3f43bde9fc26'
HEADER, BOOT, OLD = 77824, 40372224, 10799616

def need(ok,msg='Actualización dañada.'):
    if not ok: raise ValueError(msg)

def read(f,n):
    b = f.read(n)
    need(len(b) == n, 'Archivo incompleto.')
    return b

def transfer(src, dst, size):
    while size:
        b = read(src, min(1048576, size))
        dst.write(b)
        size -= len(b)

def sha(f):
    h = hashlib.sha256()
    for b in iter(lambda:f.read(1<<20),b''):h.update(b)
    return h.hexdigest()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('original', type=Path, help='ISO original de RDL v12')
    parser.add_argument('destino', type=Path, nargs='?', default=Path.cwd()/ISO)
    args=parser.parse_args()
    src, dest = args.original, args.destino
    need(not dest.exists() and not dest.is_symlink(), 'El destino ya existe. Elige un nombre nuevo.')
    package = Path(__file__).with_name('puerto.bin').read_bytes()
    need(hashlib.sha256(package).hexdigest() == UPDATE)
    magic, n, base, total, final, boot = struct.unpack('>8sQ32sQ32s32s', package[:120])
    need(magic == b'PUERTO12' and base.hex()==ORIGINAL and final.hex()==PUERTO)
    ram=(total-n-BOOT)//2
    patch=io.BytesIO(zlib.decompress(package[120:]))
    full_header, mini_header = read(patch,HEADER), read(patch,HEADER)
    with src.open('rb') as iso:
        print('Comprobando la ISO original…', flush=True)
        need(os.fstat(iso.fileno()).st_size==n and sha(iso)==ORIGINAL,'Se necesita la v12 original exacta.')
        need(shutil.disk_usage(dest.parent).free>total,'Se necesitan 1,20 GB libres.')
        print('Creando Puerto Corsario…',flush=True)
        initrd=io.BytesIO()
        while True:
            count=struct.unpack('>i',read(patch,4))[0]
            if count==0:break
            need(abs(count)<=ram-initrd.tell())
            if count>0:transfer(patch,initrd,count)
            else:
                start=struct.unpack('>I',read(patch,4))[0]
                need(start-count<=OLD)
                iso.seek(BOOT+start)
                transfer(iso,initrd,-count)
        need(initrd.tell()==ram and not patch.read(1))
        with tempfile.NamedTemporaryFile('w+b',dir=dest.parent,suffix='.iso.part',delete=False) as out:
            tmp=Path(out.name)
            try:
                out.write(full_header)
                iso.seek(HEADER)
                transfer(iso,out,n-HEADER)
                out.write(initrd.getbuffer())
                out.write(mini_header)
                iso.seek(HEADER)
                transfer(iso,out,BOOT-HEADER)
                out.write(initrd.getbuffer())
                out.flush()
                os.fsync(out.fileno())
                need(out.tell()==total)
                out.seek(n+ram)
                need(sha(out)==boot.hex())
                out.seek(0)
                need(sha(out)==PUERTO)
                out.close()
                if os.name=='nt': tmp.rename(dest)
                else: os.link(tmp,dest)
            finally:
                out.close()
                tmp.unlink(missing_ok=True)
    print(dest,total,'bytes',PUERTO)

if __name__=='__main__':
    try:main()
    except (OSError,ValueError,zlib.error) as e:sys.exit(str(e))
