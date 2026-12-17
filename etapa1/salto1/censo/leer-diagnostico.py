#!/usr/bin/env python3
"""Lee loop_census de un diagnóstico exportado por la app y lo clasifica por familias.

Uso: python3 leer-diagnostico.py diagnostico.json [cuantos]
Necesita: pip install capstone
"""
import collections, json, sys
import clasificar


def find(node, key):
    if isinstance(node, dict):
        if key in node:
            return node[key]
        for value in node.values():
            found = find(value, key)
            if found is not None:
                return found
    elif isinstance(node, list):
        for value in node:
            found = find(value, key)
            if found is not None:
                return found
    return None


def main(path, top=12):
    data = json.load(open(path, encoding='utf-8'))
    census = find(data, 'loop_census')
    if not census:
        sys.exit('El diagnóstico no trae loop_census.')
    families = collections.Counter()
    rows = []
    for loop in census['loops']:
        code = bytes.fromhex(loop['bytes'])
        family, ins = clasificar.classify(code, loop['rip'])
        steps = loop['hits'] * max(1, len(ins))
        families[family] += steps
        rows.append((steps, loop['hits'], family, loop['rip'], ins))
    total = sum(families.values()) or 1
    print(f"vueltas interpretadas anotadas={census['notes']} desplazadas={census['displaced']} bucles={len(rows)}")
    for family, steps in families.most_common():
        print(f'{100 * steps / total:6.2f}%  {steps:>14}  {family}')
    for steps, hits, family, rip, ins in sorted(rows, key=lambda r: -r[0])[:int(top)]:
        print(f'\n## {family}: ~{steps} pasos, {hits} vueltas, {rip:#x}')
        for i in ins:
            print(f'   {i.mnemonic} {i.op_str}')


if __name__ == '__main__':
    main(*sys.argv[1:])
