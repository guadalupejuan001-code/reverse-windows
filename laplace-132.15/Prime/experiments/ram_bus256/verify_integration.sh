#!/usr/bin/env bash
# Usage: bash verify_integration.sh [BUILD_DIR] [EMPTY_OUTPUT_DIR] [CXX] [READ_SPANS_0_OR_1]
# The compatibility provider is compiled in its own private translation unit.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
prime=$(cd -- "$here/../.." && pwd)
build=${1:-"$here/build-integration"}
out=${2:-"$here/integration-results"}
cxx=${3:-g++}
read_spans=${4:-0}
case "$read_spans" in
  0|1) ;;
  *) printf '%s\n' 'READ_SPANS must be 0 or 1.' >&2; exit 2 ;;
esac
mkdir -p -- "$build" "$out"
build=$(cd -- "$build" && pwd)
out=$(cd -- "$out" && pwd)
if [[ -n $(ls -A -- "$out") ]]; then
  printf '%s\n' 'Output directory is not empty; select a new path to preserve evidence.' >&2
  exit 2
fi
mx="$prime/deps/mundo-X"
rpc="$prime/deps/REVERSE-PC"
common=(-std=c++17 -O2 -pthread -DMUNDO_X_PC_STATE_RAM=1 -DMUNDO_X_RAM_BUS_BITS=256 "-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=$read_spans" -frounding-math -ffp-contract=off)
public=(-I"$prime/src" -I"$mx/native/include" -I"$mx/pc-android/native")
# Record executable, commands and result codes without overwriting older runs.
"$cxx" --version > "$out/compiler.log"
: > "$out/status.tsv"
run() {
  local label=$1
  shift
  {
    printf 'COMMAND '
    printf '%q ' "$@"
    printf '\n'
  } > "$out/$label.log"
  if "$@" >> "$out/$label.log" 2>&1; then
    printf '%s\t0\n' "$label" >> "$out/status.tsv"
  else
    local status=$?
    printf '%s\t%s\n' "$label" "$status" >> "$out/status.tsv"
    cat -- "$out/$label.log" >&2
    return "$status"
  fi
}
python3 - "$prime" "$out/source_sha256.json" <<'PY'
import hashlib, json, pathlib, subprocess, sys
root, destination = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
files = ['src/quantum_ram_authority.cpp', 'src/quantum_ram_authority.hpp',
         'src/quantum_ram_probe.hpp', 'scripts/prepare_quantum_ram_compat.py',
         'tests/quantum_ram_authority_test.cpp', 'tests/ether_state_ram_integration_test.cpp',
         'deps/mundo-X/pc-android/native/ram_bus.hpp',
         'deps/mundo-X/pc-android/native/memory_fabric.hpp',
         'deps/mundo-X/pc-android/native/ether_state_ram.hpp']
manifest = {name: hashlib.sha256((root / name).read_bytes()).hexdigest() for name in files}
heads = {}
for name in ('.', 'deps/mundo-X', 'deps/REVERSE-PC'):
    heads[name] = subprocess.check_output(['git', '-C', str(root / name), 'rev-parse', 'HEAD'], text=True).strip()
destination.write_text(json.dumps({'sha256': manifest, 'commits': heads}, indent=2) + '\n')
PY
run prepare python3 "$prime/scripts/prepare_quantum_ram_compat.py" --mundo-x "$mx" --reverse-pc "$rpc" --output "$build/compat"
cp -- "$build/compat/provenance.json" "$out/compat_provenance.json"
# Only this command has compat before all other headers. The test commands below
# intentionally omit compat and REVERSE-PC's extended runtime include surface.
run authority_compile timeout 240s "$cxx" "${common[@]}" -fvisibility=hidden -I"$build/compat" -I"$rpc/src" "${public[@]}" -c "$prime/src/quantum_ram_authority.cpp" -o "$build/quantum_ram_authority.o"
for test in quantum_ram_authority_test ether_state_ram_integration_test; do
  run "$test.compile" timeout 240s "$cxx" "${common[@]}" "${public[@]}" "$prime/tests/$test.cpp" "$build/quantum_ram_authority.o" -lz -o "$build/$test"
  run "$test.run" timeout 120s "$build/$test"
done
# Syntax-check the QRAM-packed session on the host. This does not compile JNI,
# GLES or an APK, and does not execute Android or boot Windows.
run android_boot_session.syntax timeout 120s "$cxx" "${common[@]}" "${public[@]}" \
  -I"$prime/deps/GPU-VIRTUAL/include" -I"$prime/deps/Virtual-qSSD-/include" \
  -DMUNDO_X_PC_ETHER_NEXT=1 -DREVERSE_WINDOWS_QRAM_PACKED=1 -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1 \
  -fsyntax-only "$prime/tests/android_boot_session_test.cpp"
printf '%s\n' 'PASS: real QuantumRamAuthority and EtherStateRam integration regressions; host QRAM session syntax' 
