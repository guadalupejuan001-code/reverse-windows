"""Compara las corridas del director de Laplace (apagado y encendido) en ARM:
velocidad del arranque y de la prueba en M pasos/s, cuántas instrucciones
corrió el director, y que la prueba dé la misma salida (md5 de busybox).
Uso: comparar_director.py RUNNER_TEMP"""
import glob, json, os, subprocess, sys

tmp = sys.argv[1]
filas = []
for err in sorted(glob.glob(os.path.join(tmp, 'm-director-*.err'))):
    nombre = os.path.basename(err)[2:-4]
    d = err[:-4]
    out = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'medir_motor.py'),
                          nombre, err, os.path.join(d, 'diagnostic.json')], capture_output=True, text=True).stdout
    for linea in out.splitlines():
        if linea.startswith('MOTOR '):
            filas.append(json.loads(linea[6:]))
print('%-18s %9s %9s %9s %9s %12s %12s %s' % ('config', 'prompt_s', 'prompt', 'prueba_s', 'prueba', 'director',
                                               'amplio', 'md5'))
for f in filas:
    print('%-18s %9s %9s %9s %9s %12s %12s %s' % (f['config'], f.get('prompt_s'), f.get('prompt_Mps'), f.get('prueba_s'),
          f.get('prueba_Mps'), f.get('arm64_director_steps'), f.get('arm64_director_wide_steps'), f.get('md5')))
def media(prefijo, campo):
    v = [f[campo] for f in filas if f['config'].startswith(prefijo) and f.get(campo)]
    return sum(v) / len(v) if v else None
for campo in ('prompt_Mps', 'prueba_Mps'):
    no = media('director-no', campo)
    for nivel in ('director-si', 'director-amplio'):
        si = media(nivel, campo)
        if no and si:
            print('DIRECTOR %s %s: apagado %.2f, con director %.2f M pasos/s -> %+.1f %%'
                  % (nivel, campo, no, si, 100 * (si / no - 1)))
# OpenCode: el tiempo de dos 'opencode --version' (la prueba) con el director apagado y amplio.
for campo in ('prueba_s', 'prueba_Mps'):
    no, si = media('director-oc-no', campo), media('director-oc-amplio', campo)
    if no and si:
        print('OPENCODE %s: apagado %.2f, amplio %.2f -> %+.1f %%' % (campo, no, si, 100 * (si / no - 1)))
md5 = {f.get('md5') for f in filas}
print('MISMA_SALIDA' if len(md5) == 1 and None not in md5 else 'SALIDA_DISTINTA %s' % md5)
