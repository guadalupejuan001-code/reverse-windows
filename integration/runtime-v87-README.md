# REVERSE Windows v87 · Mundo X runtime refinement

This branch carries the exact archived Windows Setup source plus reviewed
integration patches. **Build the restored checkout, not the older source files
at the root of this archive carrier.**

```bash
python integration/restore-runtime-v87.py --source-root /tmp/reverse-runtime-v87
cd /tmp/reverse-runtime-v87/Fuentes/Prime
python scripts/verify_deps.py
```

The restoration checks the v82 archive SHA256, the v86 patch/source identity,
the exact canonical Mundo X commit/tree, and the v87 patch/source identity.
The pinned GPU-VIRTUAL, REVERSE-PC and Virtual-qSSD source objects remain those
preserved by the Windows Setup milestone. The canonical Mundo X baseline and
refinement are also published in their own repository under
`feat/runtime-refine-v87-20261208`.

## What changes

- Lazy decoded JIT payloads preserve cache entry addresses and validation while
  removing eager decoded blocks from negative probes.
- A versioned code cache reuses validated MULX/ADX structure; current permissions,
  mappings, live operands, flags and guest retirement remain checked.
- QRAM page provenance survives AHCI/NVMe DMA as an optional owned description.
  QSSD verifies every full page and uses its existing Seeded journal format.
  Repeated identical pages can share one range record; ordinary dedup remains
  available for an existing Raw page.
- Diagnostic snapshots expose payload memory, code reuse, seed acquisition and
  committed hint statistics.

The work clock, seeded logical RAM capacity, 256-bit bus and v86 GPU protocol
remain the recorded configuration. The CI handoff experiment is compiled and
measured separately; it is disabled in the release configuration.

## Validation

`.github/workflows/v87-runtime-integration.yml` restores this source independently
on Linux x64, native Linux ARM64, and the Android build runner. ARM64 compares
the same ring harness against the preserved baseline and candidate, and exercises
precise guest-state contracts. DMA benchmarks preserve identical commit/fsync
work and verify the journal after reopen. The paired CI handoff experiment must
preserve guest steps and state digest.

Only after the native jobs pass does the Android job build and sign
`REVERSE-Windows-v87-Runtime-arm64-v8a.apk`, verify its package/version/ABI,
16 KiB alignment, embedded source identity and dependency/configuration bytes.
The test-signed Windows v86 driver sources are unchanged and the restoration
explicitly rejects a v87 patch that edits them.

Synthetic benchmark results do not establish Windows Setup elapsed time or
physical Adreno execution. Target-device capture remains necessary for that
claim. The package `com.reversewindows.android.eter.qramlab.runtime87` has its
own private app data and does not migrate another APK's RAM or disk state.

Detailed contracts and reproduction commands are in the restored source:
`docs/runtime-v87-refinement.md`, `docs/QRAM_QSSD_SEED_DMA.md`, and
`scripts/bench_runtime_v87.py`.
