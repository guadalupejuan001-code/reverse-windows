#!/usr/bin/env python3
"""Lee de una captura kd cuántos catálogos lleva cargados ci!I_ReloadCatalogDirectory.

Uso: python3 -I ci_catalog_counter.py captura-kd.json ci.dll

Método de la sesión v81 (Seguimiento-v81/reproduccion/contador-ci): el contador
es un DWORD local del marco de I_ReloadCatalogDirectory, en RSP+0x60. CI lo pone
a cero en la RVA 0x4c525 y lo incrementa en 0x4c774 y 0x4c8c1 cuando
I_ReloadCatalog devuelve éxito. Solo vale para la compilación de CI.dll cuyos
opcodes se comprueban abajo; el archivo lo aporta X y no se redistribuye.

Guardas: NT identificado en la captura, tamaño de CI.dll igual al del PE,
opcodes del PE en las siete RVA, y dirección de retorno a
I_ReloadCatalogDirectory+0x3d7 (RVA 0x4c8a3) en la pila de un procesador.
Sin esa dirección de retorno en las páginas de pila capturadas no hay lectura.
"""
import json
import struct
import sys

OPCODES = ((0x4c4f4, '45 33 e4'), (0x4c525, '44 89 64 24 60'),
           (0x4c75e, 'e8 f1 01 00 00 85 c0 78 13 8b 45 83'), (0x4c770, '85 c0 74 1c ff 44 24 60'),
           (0x4c89e, 'e8 b1 00 00 00 85 c0 78 20'), (0x4c8ab, '8b 45 83'),
           (0x4c8bd, '85 c0 74 21 ff 44 24 60'))
RETURN_RVA, COUNTER_OFFSET = 0x4c8a3, 0x60


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    kd = json.load(open(sys.argv[1]))
    pe = open(sys.argv[2], 'rb').read()
    header = struct.unpack_from('<I', pe, 0x3c)[0]
    sections = struct.unpack_from('<H', pe, header + 6)[0]
    optional = struct.unpack_from('<H', pe, header + 20)[0]
    size_of_image = struct.unpack_from('<I', pe, header + 24 + 56)[0]
    table = [struct.unpack_from('<8sIIII', pe, header + 24 + optional + 40 * i) for i in range(sections)]

    def at(rva, count):
        for _, virtual_size, address, raw_size, raw in table:
            if address <= rva < address + max(virtual_size, raw_size):
                return pe[raw + rva - address: raw + rva - address + count]
        return b''

    for rva, text in OPCODES:
        if at(rva, len(bytes.fromhex(text))) != bytes.fromhex(text):
            sys.exit(f'CI.dll es de otra compilación: opcode inesperado en la RVA {rva:#x}')
    nt = kd.get('nt') or {}
    if nt.get('status') != 'identity_verified':
        sys.exit('la captura no trae un NT identificado')
    ci = next((m for m in nt['modules']['entries'] if m['name'].lower() == 'ci.dll'), None)
    if not ci or ci['size'] != size_of_image:
        sys.exit('CI.dll no está cargado o su tamaño no coincide con el PE')
    base = int(ci['base'], 16)
    threads = {t['cpu']: t for t in nt.get('current_threads', [])}
    found = []
    for cpu in kd['processors']:
        pages = {int(p['va'], 16): bytes.fromhex(p['bytes_hex']) for p in cpu['pages'].values()
                 if p.get('status') == 'ok' and p.get('physical_status') == 'ok'}
        rsp = int(cpu['gpr']['rsp'], 16)
        for start, data in sorted(pages.items()):
            for offset in range(0, len(data) - 7, 8):
                slot = start + offset
                if slot < rsp or struct.unpack_from('<Q', data, offset)[0] != base + RETURN_RVA:
                    continue
                counter = slot + 8 + COUNTER_OFFSET
                value = next((struct.unpack_from('<I', d, counter - s)[0] for s, d in pages.items()
                              if s <= counter and counter + 4 <= s + len(d)), None)
                thread = threads.get(cpu['id'], {})
                found.append({'vcpu': cpu['id'], 'tid': thread.get('tid'), 'pid': thread.get('pid'),
                              'thread': thread.get('thread'), 'frame': hex(slot + 8), 'counter_va': hex(counter),
                              'catalogs_loaded': value})
    print(json.dumps({'session_steps': kd.get('session_steps'), 'ci_base': hex(base), 'observations': found}, indent=2))
    if not found:
        print('Ningún procesador tiene I_ReloadCatalogDirectory en las páginas de pila capturadas: '
              'el hilo no estaba en ejecución en ese instante o CI ya terminó la carga.', file=sys.stderr)


if __name__ == '__main__':
    main()
