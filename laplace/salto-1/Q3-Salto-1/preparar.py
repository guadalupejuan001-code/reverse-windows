#!/usr/bin/env python3
"""Restaura las cinco revisiones locales incluidas en el ZIP, sin red."""
import json
import subprocess as sp
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
ORIGIN = ROOT / 'origen'
VERSIONS = json.loads((ORIGIN / 'versiones.json').read_text(encoding='utf-8'))


def git(path, *args, data=None):
    return sp.check_output(['git', '-C', str(path), '-c', 'core.fileMode=true',
                            '-c', 'core.autocrlf=false', '-c', 'core.hooksPath=/dev/null',
                            *args], input=data).decode().strip()


def check(ok, name, message):
    if not ok:
        raise SystemExit(f'{name} · {message}')


def restore(name, rec):
    path = ROOT / 'Prime'
    if name != 'Prime':
        path = path / 'deps' / name
    sha = rec['commit']
    check(path.is_dir(), name, 'faltan las fuentes')
    if not (path / '.git').exists():
        roots = [p for p in path.iterdir() if p.name != '.git' and
                 (name != 'Prime' or p.name != 'deps')]
        executable = set(rec['ejecutables'])
        for base in roots:
            for p in ([base] if base.is_file() else base.rglob('*')):
                if p.is_file() and not p.is_symlink():
                    p.chmod(0o755 if p.relative_to(path).as_posix() in executable else 0o644)
        git(path, 'init', '--quiet', '--object-format=sha1')
        git(path, 'add', '-f', '--', *(p.name for p in roots))
        check(git(path, 'write-tree') == rec['tree'], name, 'árbol diferente al incluido')
        raw = (ORIGIN / (name + '.commit')).read_bytes()
        check(git(path, 'hash-object', '-w', '-t', 'commit', '--stdin', data=raw) == sha,
              name, 'metadatos diferentes')
        (path / '.git/shallow').write_text(sha + '\n', encoding='ascii')
        git(path, 'checkout', '--quiet', '--detach', sha)
    check(git(path, 'rev-parse', 'HEAD') == sha, name, 'ya existe otra revisión')
    check(git(path, 'rev-parse', 'HEAD^{tree}') == rec['tree'], name, 'árbol incorrecto')
    check(not git(path, 'status', '--porcelain'), name, 'hay cambios locales, se conservaron')
    print('OK', name, sha, flush=True)


if __name__ == '__main__':
    for key, record in VERSIONS.items():
        restore(key, record)
    sp.run([sys.executable, '-B', str(ROOT / 'Prime/scripts/verify_deps.py')], check=True)
