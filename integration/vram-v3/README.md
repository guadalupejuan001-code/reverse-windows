# VRAM transport integration

This package applies to the exact previous Prime delivery
`186bdb56664c87d1cc55e18616967ce4f6fba4fa`. Mundo X remains pinned to
`f1afea60d3c47bdab9d3fbe0e417e01c6153e83a`; all four dependency repositories
and the earlier alpha fixes are retained.

From this carrier repository, run:

```bash
python3 integration/vram-v3/restore.py --output /absolute/new/directory
```

The candidate is placed in `candidate/Prime` beneath that new directory.
The exact prior delivery remains in `previous/candidate/Prime`. The source
archive is checked by SHA-256, both patch chains reconstruct exact Git trees
and commits, and no existing input checkout is edited.

The candidate adds independently controlled read/write cache views, exact
four/eight-stream QSSD integrity processing, alias and failure contracts,
and a Windows build check for both display miniport variants. A successful
native test or WDK compilation does not prove Windows guest execution.

The workflow `vram-v3.yml` builds the complete ARM64 test inventory at 256 and
512, compares real transferred payloads with one-switch controls, builds
the Windows display packages, and builds a signed ARM64 validation APK.
The APK uses a separate `.alpha1.vram3` package suffix and a temporary test
signing identity. It does not replace an installed alpha package.

Consult the workflow artifacts for measured results; this README does not
claim a speedup before that evidence exists. VRAM512 remains a separate
experimental switch and is not enabled by the new cache-view paths.
