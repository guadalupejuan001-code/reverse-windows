#!/usr/bin/env python3
"""Export the pinned Entidad Laplace reference without local Git configuration."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import zipfile

EXPECTED = '285fc787562a5f30989f26ff68dddfbbc35f94b2'
EXPECTED_TREE = '038dc4fb6c2a1e24590d3f32baea6e9c6463205b'

def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    repo, out = args.repo.resolve(), args.output.resolve()
    assert git(repo, 'rev-parse', 'HEAD').decode().strip() == EXPECTED
    assert git(repo, 'rev-parse', 'HEAD^{tree}').decode().strip() == EXPECTED_TREE
    assert not git(repo, 'status', '--porcelain').strip()
    out.mkdir(parents=True, exist_ok=True)
    archive = out / '03-LAPLACE-FUENTES-REFERENCIA.zip'
    subprocess.run(['git', '-C', str(repo), 'archive', '--format=zip',
                    '--prefix=ENTIDAD-LAPLACE/', '--output=' + str(archive), EXPECTED], check=True)
    entries = []
    with zipfile.ZipFile(archive) as z:
        for info in z.infolist():
            if info.is_dir():
                continue
            payload = z.read(info)
            entries.append({'path': info.filename, 'bytes': len(payload),
                            'sha256': hashlib.sha256(payload).hexdigest()})
    assert len(entries) == 838, len(entries)
    manifest = {
        'schema': 'claude-laplace-reference-v1',
        'repository': 'https://github.com/guadalupejuan001-code/entidad-laplace',
        'commit': EXPECTED, 'tree': EXPECTED_TREE,
        'scope': 'Exact tracked reference snapshot; not connected to Prime v87 and not revalidated as a whole in this handoff',
        'git_history_included': False,
        'files': entries,
    }
    readme = '''# Entidad Laplace: referencia para integrar con Mundo X

Este ZIP contiene los 838 archivos versionados del commit
285fc787562a5f30989f26ff68dddfbbc35f94b2. Se exportó directamente con git archive;
no incluye configuración Git, claves, dependencias descargadas ni builds locales.

## Lectura útil para la pregunta actual

1. docs/SALTO_E005.md y docs/SALTO_E005_AUDITORIA_2026-10-28.md:
   composición de leyes afines y salto temporal en XI/REVERSE-PC.
2. salto/ y tools/salto.mjs: implementación y compilación de esas reglas.
3. docs/EXABYTE_P005.md y docs/EXABYTE_P005_RESULTADOS.md:
   consultas y conteo de Regla 90 mediante identidades algebraicas.
4. docs/FISICA_P001*.md, docs/FISICA_P002*.md, docs/COSMOLOGIA_P003*.md
   y docs/COSMOLOGIA_P004*.md: modelos físicos, casos y límites declarados.

Los módulos financieros, PDE, aprendizaje y Android permanecen en la exportación
para conservar la identidad del árbol. No deben confundirse entre sí ni usarse
como evidencia de exactitud universal. Los resultados históricos publicados en
este repo no se volvieron a ejecutar íntegramente durante el handoff v87.

Esta es una referencia separada. Prime v87 no despacha automáticamente sus
instrucciones a estos laboratorios. Los documentos históricos fijan otros SHAs
de REVERSE-PC y Mundo X; no reemplazar las dependencias v87 con ellos.

El manifiesto adjunto enumera tamaño y SHA-256 de cada archivo exportado.
Para recuperar identidad Git e historia desde su origen público:

    git clone https://github.com/guadalupejuan001-code/entidad-laplace.git
    git -C entidad-laplace checkout --detach 285fc787562a5f30989f26ff68dddfbbc35f94b2

Para la integración propuesta y las pruebas actuales del núcleo, leer primero
el ZIP 00 de contexto. Para la fuente activa de Windows, usar el ZIP 01.
'''
    with zipfile.ZipFile(archive, 'a', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        z.writestr('LEER-PRIMERO-LAPLACE.md', readme)
        z.writestr('MANIFEST-LAPLACE.json', json.dumps(manifest, indent=2, ensure_ascii=False) + '\n')
    with zipfile.ZipFile(archive) as z:
        assert z.testzip() is None
        for item in entries:
            assert hashlib.sha256(z.read(item['path'])).hexdigest() == item['sha256']
    sha = hashlib.sha256(archive.read_bytes()).hexdigest()
    (out / '03-LAPLACE-FUENTES-REFERENCIA.sha256').write_text(f'{sha}  {archive.name}\n')
    (out / '03-LAPLACE-MANIFEST.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps({'archive': str(archive), 'bytes': archive.stat().st_size,
                      'sha256': sha, 'tracked_files': len(entries),
                      'commit': EXPECTED, 'tree': EXPECTED_TREE}))

if __name__ == '__main__':
    main()
