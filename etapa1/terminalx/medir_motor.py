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
    # Por qué no se tradujo el resto: las causas más grandes de retiro escalar, por familia.
    filas = (d.get('mundo_x_state', {}).get('family_work', {}).get('scalar_fallback_by_family', {})
             .get('rows', {}))
    for familia, f in filas.items():
        causas = sorted(((v, k) for k, v in f.get('by_cause', {}).items() if v), reverse=True)[:3]
        fila['escalar_' + familia] = [f.get('retired')] + ['%s=%d' % (k, v) for v, k in causas]
    a64 = d.get('ether_arm64', {})
    for k in ('translated', 'executed_blocks', 'guest_steps', 'data_fallbacks', 'invalidated',
              'unsupported_block_fallbacks', 'chain_steps', 'native_compile_ns', 'hits',
              'code_version_hits', 'code_byte_checks', 'code_bytes_read', 'chain_dispatches', 'chain_links'):
        if k in a64:
            fila['arm64_' + k] = a64[k]
    lap = d.get('laplace', {})
    fila['laplace_pasos'] = lap.get('steps')
    fila['laplace_ciclos'] = lap.get('cycles')
    fila['espera'] = lap.get('waiting')
    fila['interpretados'] = [(o['opcode'], o['steps']) for o in d.get('interpreted_opcodes', {}).get('top', [])[:14]]
    # Qué instrucciones exactas no tradujo Éter (primeros bytes, prefijos incluidos) y por qué.
    abrev = {'forma_inicial_no_decodificada': 'inicio', 'prefijo_rechazado_por_sufijo': 'sufijo',
             'bloque_de_una_instruccion': 'sola'}
    fila['no_traducidas'] = ['%s:%s=%d' % (abrev.get(f['cause'], f['cause']), f['bytes'], f['steps'])
                             for f in d.get('untranslated_forms', {}).get('top', [])[:40]]
except (OSError, ValueError) as e:
    fila['diagnostico'] = str(e)
print('MOTOR', json.dumps(fila, ensure_ascii=False))
