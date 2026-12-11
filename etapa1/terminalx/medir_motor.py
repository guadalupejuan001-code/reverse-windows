"""Resume una corrida de la sonda: tiempo al prompt, tiempo de la prueba de
CPU y cuánto trabajo hicieron Éter (traducido a ARM64), los lotes y Laplace.
Uso: medir_motor.py NOMBRE ERR DIAGNOSTIC.JSON"""
import json, re, sys

nombre, err, diag = sys.argv[1:4]
texto = open(err, errors='replace').read()
prompt = re.search(r'encontrado .* en (\d+) pasos, ([\d.]+) s', texto)
prueba = re.search(r'respuesta .* en (\d+) pasos, ([\d.]+) s despues', texto)
fila = {'config': nombre,
        'prompt_s': float(prompt.group(2)) if prompt else None,
        'prompt_Mpasos': int(prompt.group(1)) // 1_000_000 if prompt else None,
        'prueba_s': float(prueba.group(2)) if prueba else None}
try:
    d = json.load(open(diag))
    c = d.get('ether_coverage', {})
    total = c.get('phase_steps') or 1
    for k in ('translated_steps', 'batched_steps', 'projected_steps', 'laplace_jumped_steps'):
        if k in c:
            fila[k.replace('_steps', '_%')] = round(100 * c[k] / total, 1)
    def buscar(o, ruta=''):
        if isinstance(o, dict):
            for k, v in o.items():
                if 'laplace' in k.lower() and isinstance(v, (int, float)) and v:
                    fila[(ruta + '.' + k).strip('.')[-40:]] = v
                buscar(v, ruta + '.' + k)
    buscar(d)
except (OSError, ValueError) as e:
    fila['diagnostico'] = str(e)
print('MOTOR', json.dumps(fila, ensure_ascii=False))
