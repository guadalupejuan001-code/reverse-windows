#!/usr/bin/env python3
"""Une la instalación completa de RDL v12 Corsario 14 en un archivo nuevo."""
from pathlib import Path
import argparse,hashlib,os,sys,tempfile
BASE=Path(__file__).resolve().parent
NOMBRE="RDL-v12-Corsario-14.iso"
FINAL="4c257135c61243f3a41e6e23b2251f919563c7f09023e599f04c9beafd052549"
def unir(carpeta,destino):
    if destino.exists() or destino.is_symlink(): raise ValueError("Se conserva el destino existente. Elige un nombre nuevo.")
    hashes=[s.split()[0] for s in (BASE/'PARTES.sha256').read_text().splitlines()]
    if len(hashes)!=12:raise ValueError("Se requieren las doce huellas originales.")
    grupos=[]
    for n in range(1,13):
        nombre=NOMBRE+(".%03d"%n)
        if (carpeta/nombre).is_file(): piezas=[carpeta/nombre]
        else:
            candidatos=list(carpeta.rglob(nombre))
            if len(candidatos)==1: piezas=candidatos
            elif n>=11: piezas=[BASE/'partes'/(nombre+'.%02d'%p) for p in range(1,26)]
            else:raise ValueError("Falta una copia única de "+nombre)
        if sum(x.stat().st_size for x in piezas)!=(100000000 if n<12 else 99013888):
            raise ValueError("Tamaño incorrecto en "+nombre)
        grupos.append(piezas)
    total=hashlib.sha256()
    try:
        f=destino.open('xb')
    except FileExistsError:
        raise ValueError("El destino existe. Se conserva intacto.")
    try:
        with f:
            for n,piezas in enumerate(grupos,1):
                h=hashlib.sha256()
                for p in piezas:
                    with p.open("rb") as s:
                        for b in iter(lambda:s.read(1048576),b''):
                            total.update(b)
                            h.update(b)
                            f.write(b)
                if h.hexdigest()!=hashes[n-1]:raise ValueError("Huella incorrecta en el grupo %03d"%n)
                print("%02d/12 OK"%n,flush=True)
            f.flush()
            os.fsync(f.fileno())
            if f.tell()!=1199013888 or total.hexdigest()!=FINAL:raise ValueError("ISO incorrecta")
    except BaseException:
        destino.unlink(missing_ok=True)
        raise
    print(destino,1199013888,FINAL)
if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('directorio',type=Path,help='Carpeta con las diez partes de Drive')
    ap.add_argument('destino',type=Path,nargs='?',default=Path.cwd()/NOMBRE)
    a=ap.parse_args()
    try:unir(a.directorio,a.destino)
    except (OSError,ValueError) as e:sys.exit(str(e))
