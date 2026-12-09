#!/usr/bin/env python3
"""Restore the immutable alpha archive, the previous delivery and this patch."""
import argparse
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    carrier = here.parent.parent
    previous = carrier / 'integration/throughput-v2'
    out = args.output.resolve()
    if out.exists() or args.output.is_symlink() or not out.parent.is_dir():
        raise ValueError('Choose a new output directory with an existing parent')
    out.mkdir()
    subprocess.run([sys.executable, str(previous / 'restore_alpha.py'),
                    '--parts', str(carrier / 'alpha-v1-source.parts'),
                    '--output', str(out / 'alpha')], check=True)
    subprocess.run([sys.executable, str(previous / 'apply_all.py'),
                    '--prime', str(out / 'alpha/Fuentes/Prime'),
                    '--output', str(out / 'previous')], check=True)
    subprocess.run([sys.executable, str(here / 'apply_patches.py'),
                    '--prime', str(out / 'previous/candidate/Prime'),
                    '--output', str(out / 'candidate')], check=True)
    print('VRAM_PATCH_CHAIN_PASS ' + str(out / 'candidate/Prime'))


if __name__ == '__main__':
    main()
