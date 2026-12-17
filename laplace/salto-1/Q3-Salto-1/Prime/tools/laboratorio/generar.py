#!/usr/bin/env python3
"""Compila los programas del laboratorio a binarios planos x86-64 cargados en
0x200000 y escribe android/app/src/main/cpp/lab_programs.hpp con sus bytes.
Requiere gcc y binutils para x86-64. Reproducible: mismas fuentes, mismos bytes."""
import hashlib, pathlib, subprocess, sys, tempfile

aqui = pathlib.Path(__file__).resolve().parent
prime = aqui.parent.parent
salida = prime / 'android/app/src/main/cpp/lab_programs.hpp'
CFLAGS = ['-O2', '-ffreestanding', '-fno-pic', '-fno-pie', '-mno-red-zone', '-mgeneral-regs-only',
          '-fno-stack-protector', '-fcf-protection=none', '-fno-asynchronous-unwind-tables',
          '-fno-builtin', '-march=x86-64', '-mtune=generic']
PROGRAMAS = ['contar.S', 'llenar.S', 'rep_stosq.S', 'cerrojo.S', 'multiplicar.S', 'sha256.c']

def compilar(fuente, tmp):
    objetos = []
    for f in ['inicio.S', fuente]:
        o = tmp / (f + '.o')
        subprocess.run(['gcc', *CFLAGS, '-I', str(aqui), '-c', str(aqui / f), '-o', str(o)], check=True)
        objetos.append(str(o))
    elf = tmp / (fuente + '.elf')
    subprocess.run(['ld', '-nostdlib', '-static', '-e', '_start', '-Ttext=0x200000',
                    '--section-start=.text.inicio=0x200000', '-z', 'noexecstack', '-o', str(elf), *objetos], check=True)
    plano = tmp / (fuente + '.bin')
    subprocess.run(['objcopy', '-O', 'binary', '--only-section=.text*', '--only-section=.rodata*', str(elf), str(plano)], check=True)
    dis = subprocess.run(['objdump', '-d', '-M', 'intel', str(elf)], check=True, capture_output=True, text=True).stdout
    if 'xmm' in dis or 'ymm' in dis:
        sys.exit(f'{fuente}: usa registros SSE/AVX')
    simbolos = subprocess.run(['nm', str(elf)], check=True, capture_output=True, text=True).stdout
    if '_start' not in simbolos:
        sys.exit(f'{fuente}: sin _start')
    inicio = int(next(l.split()[0] for l in simbolos.splitlines() if l.endswith(' _start')), 16)
    if inicio != 0x200000:
        sys.exit(f'{fuente}: _start en {inicio:#x}')
    # .rodata va detrás del texto: comprobar que el binario plano lo contiene en su sitio.
    secciones = subprocess.run(['objdump', '-h', str(elf)], check=True, capture_output=True, text=True).stdout
    return plano.read_bytes(), dis, secciones

with tempfile.TemporaryDirectory() as t:
    tmp = pathlib.Path(t)
    lineas = ['// Generado por tools/laboratorio/generar.py. No editar a mano.',
              '#pragma once', '#include <array>', '#include <cstdint>', '', 'namespace lab {', '']
    for p in PROGRAMAS:
        datos, dis, secciones = compilar(p, tmp)
        nombre = p.split('.')[0]
        sha = hashlib.sha256(datos).hexdigest()
        lineas.append(f'// {p}: {len(datos)} bytes, sha256 {sha}')
        lineas.append(f'inline constexpr std::array<std::uint8_t, {len(datos)}> k_{nombre}{{')
        for i in range(0, len(datos), 16):
            lineas.append('    ' + ', '.join(f'0x{b:02x}' for b in datos[i:i+16]) + ',')
        lineas.append('};')
        lineas.append('')
        (aqui / 'desensamblado').mkdir(exist_ok=True)
        (aqui / 'desensamblado' / f'{nombre}.txt').write_text(secciones + '\n' + dis)
        print(f'{p:16s} {len(datos):6d} bytes  sha256 {sha[:16]}')
    lineas.append('}  // namespace lab')
    salida.write_text('\n'.join(lineas) + '\n')
print('escrito', salida)
