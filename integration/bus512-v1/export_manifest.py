#!/usr/bin/env python3
"""Export exact single-child commits and patches for the bus512 comparison.

The supplied baseline and candidate checkouts must both be clean. This only
writes the delivery manifest and patches; it does not change either checkout.
"""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import subprocess


def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args])


def identity(repo):
    if git(repo, 'status', '--porcelain=v1', '--untracked-files=all').strip():
        raise ValueError('Source checkout is not clean: ' + str(repo))
    return {key: git(repo, 'rev-parse', ref).decode().strip()
            for key, ref in [('commit', 'HEAD'), ('tree', 'HEAD^{tree}') ]}


def commit_details(repo, expected):
    raw = git(repo, 'cat-file', 'commit', expected['commit'])
    headers, message = raw.split(b'\n\n', 1)
    result = dict(expected, parents=[], message_base64=base64.b64encode(message).decode())
    for line in headers.decode('utf-8').splitlines():
        name, value = line.split(' ', 1)
        if name == 'parent':
            result['parents'].append(value)
        elif name in ('author', 'committer'):
            found = re.fullmatch(r'(.*) <([^<>]*)> ([0-9]+ [+-][0-9]{4})', value)
            if not found:
                raise ValueError('Unexpected commit identity: ' + line)
            result[name] = dict(zip(('name', 'email', 'date'), found.groups()))
        elif name != 'tree':
            raise ValueError('Unsupported extended commit header: ' + name)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=Path(__file__).resolve().parent)
    args = parser.parse_args()
    base, candidate, output = args.baseline.resolve(), args.candidate.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    (output / 'patches').mkdir(exist_ok=True)
    repositories = {}
    for name, path in [('mundo_x', 'deps/mundo-X'), ('prime', '.')]:
        before, after = identity(base / path), identity(candidate / path)
        target = commit_details(candidate / path, after)
        if target['parents'] != [before['commit']]:
            raise ValueError('Export requires exactly one child of the immutable baseline: ' + name)
        patch = git(candidate / path, 'diff', '--binary', '--full-index', before['commit'], after['commit'], '--')
        if not patch:
            raise ValueError('Empty candidate change: ' + name)
        patch_path = 'patches/' + name + '.patch'
        (output / patch_path).write_bytes(patch)
        repositories[name] = {
            'base': before, 'target': target,
            'patch': {'file': patch_path, 'sha256': hashlib.sha256(patch).hexdigest()},
            'changed_paths': git(candidate / path, 'diff', '--name-only', before['commit'], after['commit'], '--').decode().splitlines(),
        }
    dependencies = []
    for path in ('deps/GPU-VIRTUAL', 'deps/Virtual-qSSD-', 'deps/REVERSE-PC'):
        before, after = identity(base / path), identity(candidate / path)
        if before != after:
            raise ValueError('Unexpected dependency change: ' + path)
        dependencies.append({'checkout': path, **after})
    manifest = {
        'schema': 'reverse-prime-bus512-v1',
        'base_name': 'alpha v1 Laplace 5 with throughput and VRAM integration',
        'repositories': repositories,
        'dependencies': dependencies,
    }
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps({'targets': {name: spec['target']['commit'] for name, spec in repositories.items()},
                      'manifest_sha256': hashlib.sha256((output / 'manifest.json').read_bytes()).hexdigest()}))


if __name__ == '__main__':
    main()
