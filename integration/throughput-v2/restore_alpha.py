#!/usr/bin/env python3
"""Restore the immutable alpha v1 archive into a new local directory."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import stat
import subprocess
import zipfile

SOURCE_SHA256 = 'aa3d6bbb11ce89953c87a3347fc95342717cd2a729b1c93288176d8801c7cf8e'
PINS = {
    '': 'b21386d2652c3d75290994a36ec9b5dc829510f6',
    'deps/mundo-X': '9d0d0a8d8f04f0712925354a1df436a2a2965ab4',
    'deps/GPU-VIRTUAL': 'd97b64a838113480898bde75b423c0e7ff3916c4',
    'deps/Virtual-qSSD-': 'de67569bf1cbb37bff3eb283a417c09f61e1a854',
    'deps/REVERSE-PC': 'd1f510eaa8d1122f5374c9a7cbbce2e62d5dbcb7',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--parts', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.is_symlink():
        raise ValueError('Output must not exist')
    parts = sorted(args.parts.glob('*.bin'))
    if [p.name for p in parts] != [f'{n:03}.bin' for n in range(25)]:
        raise ValueError('Expected exactly 000.bin through 024.bin')
    payload = b''.join(p.read_bytes() for p in parts)
    if hashlib.sha256(payload).hexdigest() != SOURCE_SHA256:
        raise ValueError('Alpha v1 source SHA256 mismatch')
    import io
    with zipfile.ZipFile(io.BytesIO(payload)) as archive:
        seen = set()
        for info in archive.infolist():
            name = info.filename
            path = PurePosixPath(name)
            if (path.is_absolute() or '..' in path.parts or '\\' in name
                    or ':' in path.parts[0] or name in seen
                    or stat.S_ISLNK(info.external_attr >> 16)):
                raise ValueError('Unsafe archive member: ' + name)
            seen.add(name)
        args.output.mkdir(parents=False)
        archive.extractall(args.output)
    prime = args.output.resolve() / 'Fuentes/Prime'
    for relative, expected in PINS.items():
        repo = prime / relative
        actual = subprocess.check_output(['git', '-C', str(repo), 'rev-parse', 'HEAD'], text=True).strip()
        if actual != expected:
            raise ValueError('Wrong alpha repository: ' + relative)
        # This destination was just created by this invocation. The archive
        # contains Git objects, so populate its working files from that HEAD.
        subprocess.run(['git', '-C', str(repo), '-c', 'advice.detachedHead=false',
                        'checkout', '--quiet', '--detach', '--force', 'HEAD'], check=True)
        if subprocess.check_output(['git', '-C', str(repo), 'status', '--porcelain',
                                    '--untracked-files=normal'], text=True).strip():
            raise ValueError('Restored checkout is not clean: ' + relative)
    subprocess.run(['python3', str(prime / 'scripts/verify_deps.py')], check=True)
    print('ALPHA_V1_RESTORED ' + json.dumps({'prime': str(prime), 'source_sha256': SOURCE_SHA256,
                                           'pins': PINS}, sort_keys=True))


if __name__ == '__main__':
    main()
