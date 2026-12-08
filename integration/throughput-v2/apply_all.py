#!/usr/bin/env python3
"""Apply the complete patch chain from original alpha v1 or the 162-test baseline.

The input checkout is read-only. Output must be a new directory. The resulting
worktrees share Git objects with the input, so keep the input repositories.
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prime', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    package = Path(__file__).resolve().parent
    source = args.prime.resolve(strict=True)
    output = args.output.resolve()
    if args.output.is_symlink() or output.exists() or not output.parent.is_dir():
        raise RuntimeError('Choose a new output directory with an existing parent')
    if source == output or source in output.parents:
        raise RuntimeError('Output must be outside the input checkout')
    manifest = json.loads((package / 'manifest.json').read_text())
    baseline_manifest = json.loads((package / 'base-read-fixes/manifest.json').read_text())
    head = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    original = baseline_manifest['repositories']['prime']['base']['commit']
    baseline = manifest['repositories']['prime']['base']['commit']
    if head not in (original, baseline):
        raise RuntimeError('Input HEAD is neither original alpha v1 nor the exact 162-test baseline')
    if head == original:
        subprocess.run([sys.executable, str(package / 'base-read-fixes/apply_patches.py'),
                        '--prime', str(source), '--check-only'], check=True)
    else:
        subprocess.run([sys.executable, str(package / 'apply_patches.py'),
                        '--prime', str(source), '--check-only'], check=True)
    output.mkdir()
    try:
        if head == original:
            subprocess.run([sys.executable, str(package / 'base-read-fixes/apply_patches.py'),
                            '--prime', str(source), '--output', str(output / 'baseline')], check=True)
            source = output / 'baseline/Prime'
        subprocess.run([sys.executable, str(package / 'apply_patches.py'),
                        '--prime', str(source), '--output', str(output / 'candidate')], check=True)
    except BaseException:
        print('Incomplete isolated output preserved for diagnosis: ' + str(output), file=sys.stderr)
        raise
    print('COMPLETE_PATCH_CHAIN_PASS ' + str(output / 'candidate/Prime'))


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, OSError, KeyError, ValueError, subprocess.CalledProcessError) as error:
        print('COMPLETE_PATCH_CHAIN_REJECTED ' + str(error), file=sys.stderr)
        sys.exit(1)
