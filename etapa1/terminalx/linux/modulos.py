"""Módulos del kernel para el initramfs de Terminal-X: escribe modules.dep (sin
depmod) y agrega a la lista del initramfs el árbol /lib/modules.
Uso: modulos.py RAIZ_DE_MODULOS VERSION LISTA_INITRAMFS"""
import os, subprocess, sys

raiz, version, lista = sys.argv[1], sys.argv[2], sys.argv[3]
base = os.path.join(raiz, 'lib/modules', version)
for basura in ('build', 'source'):
    if os.path.islink(os.path.join(base, basura)):
        os.unlink(os.path.join(base, basura))
mods = {}
for d, _, archivos in os.walk(os.path.join(base, 'kernel')):
    for f in archivos:
        if f.endswith('.ko'):
            mods[f[:-3].replace('-', '_')] = os.path.relpath(os.path.join(d, f), base)
deps = {}
for nombre, ruta in mods.items():
    info = subprocess.run(['objcopy', '-O', 'binary', '--only-section=.modinfo', os.path.join(base, ruta),
                           '/dev/stdout'], capture_output=True, check=True).stdout
    campos = dict(x.split('=', 1) for x in info.decode('latin1').split('\0') if '=' in x)
    deps[nombre] = [d.replace('-', '_') for d in campos.get('depends', '').split(',') if d]

def orden(n, vistos, salida):  # orden de carga: primero las dependencias
    for d in deps[n]:
        if d not in vistos:
            vistos.add(d)
            orden(d, vistos, salida)
            salida.append(d)
    return salida

with open(os.path.join(base, 'modules.dep'), 'w') as f:
    for n, ruta in sorted(mods.items()):
        f.write(ruta + ':' + ''.join(' ' + mods[d] for d in reversed(orden(n, set(), []))) + '\n')
lineas = ['dir /lib 0755 0 0']
for d, dirs, archivos in os.walk(os.path.join(raiz, 'lib')):
    dirs.sort()
    rel = os.path.relpath(d, raiz)
    if rel != 'lib':
        lineas.append(f'dir /{rel} 0755 0 0')
    for f in sorted(archivos):
        lineas.append(f'file /{rel}/{f} {d}/{f} 0644 0 0')
with open(lista, 'a') as f:
    f.write('\n'.join(lineas) + '\n')
print(len(mods), 'módulos')
