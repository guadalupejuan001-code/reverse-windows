#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} == --help || ${1:-} == -h ]]; then
    printf '%s\n' 'bash scripts/construir-apk.sh [DIRECTORIO_PRIME]'
    printf '%s\n' 'QRAM_RAM_BUS_BITS=64|128|256|512 (256); QRAM_EXPERIMENTAL_RAM_READ_SPANS=ON|OFF (OFF).'
    printf '%s\n' 'QRAM_EXPERIMENTAL_VRAM_BUS512=ON|OFF (OFF; transporte VRAM opcional para mediciones).'
    printf '%s\n' 'QRAM_ETHER_BULK_RULE_READ, QRAM_ETHER_DENSE_WRITE_REUSE, QRAM_QSSD_READ_EXTENTS, QRAM_NVME_PRP_SCRATCH y QRAM_GPU_RESIDENT_PRESENT: ON|OFF (ON).'
    printf '%s\n' 'QRAM_QSSD_REPEAT_HASH y QRAM_GPU_CONTIGUOUS_COPY: ON|OFF (OFF). Todas se registran y verifican en la compilación.'
    printf '%s\n' 'QRAM_GPU_READ_VIEW, QRAM_GPU_WRITE_VIEW y QRAM_QSSD_DIGEST8: ON|OFF (ON).'
    printf '%s\n' 'QRAM_RAM_BUS512_BULK y QRAM_VRAM_BUS512_BULK: ON|OFF (OFF). Con el bus de 512 bits, mueven también las transferencias largas en operandos de 64 bytes en vez de dejarlas a la copia del anfitrión.'
    printf '%s\n' 'QRAM_APK_LABEL cambia sólo la etiqueta visible; QRAM_APK_PACKAGE_SUFFIX permite una APK de validación separada.'
    printf '%s\n' 'QRAM_WORK_CLOCK_STEPS_PER_SECOND=0|3579545..1000000000 (32000000; 0 = reloj de host); QRAM_CI_MULSUB32_HOOK=ON|OFF (ON); QRAM_JIT_CACHE_BUDGET_MIB=0.. (512; 0 = sin tope).'
    printf '%s\n' 'QRAM_WORK_CLOCK_TURN_STEPS=32..4096 (512); QRAM_ZERO_FILL_BURST_PAGES=1..512 (64; 1 = una página por toma del bus).'
    printf '%s\n' 'QRAM_BUILD_DIR debe estar fuera del checkout; conserva configuración, comandos y ELF unstripped en evidence/.'
    exit 0
fi
if (( $# > 1 )); then
    printf '%s\n' 'bash scripts/construir-apk.sh [DIRECTORIO_PRIME]' >&2
    exit 2
fi
source_root=$(realpath "${1:-$(dirname -- "${BASH_SOURCE[0]}")/..}")
source_sha=$(git -C "$source_root" rev-parse --verify HEAD)
check_source() {
    if [[ "$(git -C "$source_root" rev-parse --verify HEAD)" != "$source_sha" ||
          -n "$(git -C "$source_root" status --porcelain --untracked-files=normal)" ]]; then
        printf '%s\n' 'La compilación requiere un checkout limpio y el mismo commit de principio a fin.' >&2
        exit 3
    fi
}
check_source
abi=arm64-v8a
sdk=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}
: "${sdk:?Define ANDROID_SDK_ROOT con Android SDK 35 y build-tools 35.0.0}"
sdk=$(realpath "$sdk")
jdk=${JAVA_HOME:-}
if [[ -z "$jdk" ]]; then
    javac=$(command -v javac)
    jdk=$(dirname "$(dirname "$(realpath "$javac")")")
fi
jdk=$(realpath "$jdk")
ndk=$(realpath "${ANDROID_NDK_ROOT:-$sdk/ndk/27.2.12479018}")
cmake=$(realpath "$(command -v "${QRAM_CMAKE:-cmake}")")
android_tools="$sdk/build-tools/35.0.0"
android_jar="$sdk/platforms/android-35/android.jar"
llvm="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"
app="$source_root/android/app/src/main"
release=$(python3 - "$source_root/config/integration-manifest.json" <<'PY'
import json
from pathlib import Path
import sys

release = json.loads(Path(sys.argv[1]).read_text(encoding='utf-8'))['qram_release']
print(release['version_name'], release['version_code'], release['package_suffix'],
      release['label'], sep='\t')
PY
)
IFS=$'\t' read -r version version_code local_suffix label <<< "$release"
label=${QRAM_APK_LABEL:-$label}
: "${version:?Versión QRAM ausente}"
: "${version_code:?VersionCode QRAM ausente}"
ram_bus_bits=${QRAM_RAM_BUS_BITS:-256}
read_spans=${QRAM_EXPERIMENTAL_RAM_READ_SPANS:-OFF}
vram_bus512=${QRAM_EXPERIMENTAL_VRAM_BUS512:-OFF}
if [[ ! "$ram_bus_bits" =~ ^(64|128|256|512)$ || ! "$read_spans" =~ ^(ON|OFF)$ || ! "$vram_bus512" =~ ^(ON|OFF)$ ]]; then
    printf '%s\n' 'QRAM_RAM_BUS_BITS requiere 64/128/256/512; QRAM_EXPERIMENTAL_RAM_READ_SPANS y QRAM_EXPERIMENTAL_VRAM_BUS512 requieren ON/OFF.' >&2
    exit 2
fi
throughput_args=()
for throughput_option in ETHER_BULK_RULE_READ ETHER_DENSE_WRITE_REUSE QSSD_READ_EXTENTS \
        QSSD_REPEAT_HASH QSSD_DIGEST8 NVME_PRP_SCRATCH GPU_CONTIGUOUS_COPY GPU_RESIDENT_PRESENT \
        GPU_READ_VIEW GPU_WRITE_VIEW RAM_BUS512_BULK VRAM_BUS512_BULK; do
    throughput_default=ON
    case "$throughput_option" in QSSD_REPEAT_HASH|GPU_CONTIGUOUS_COPY|RAM_BUS512_BULK|VRAM_BUS512_BULK) throughput_default=OFF ;; esac
    throughput_env="QRAM_$throughput_option"
    throughput_value=${!throughput_env:-$throughput_default}
    if [[ ! "$throughput_value" =~ ^(ON|OFF)$ ]]; then
        printf '%s requiere ON/OFF.\n' "$throughput_env" >&2
        exit 2
    fi
    throughput_args+=("-DREVERSE_WINDOWS_$throughput_option=$throughput_value")
done
work_clock=${QRAM_WORK_CLOCK_STEPS_PER_SECOND:-32000000}
ci_hook=${QRAM_CI_MULSUB32_HOOK:-ON}
jit_cache_mib=${QRAM_JIT_CACHE_BUDGET_MIB:-512}
turn_steps=${QRAM_WORK_CLOCK_TURN_STEPS:-512}
zero_fill_pages=${QRAM_ZERO_FILL_BURST_PAGES:-64}
if [[ ! "$work_clock" =~ ^[0-9]+$ || ! "$ci_hook" =~ ^(ON|OFF)$ || ! "$jit_cache_mib" =~ ^[0-9]+$ ]]; then
    printf '%s\n' 'QRAM_WORK_CLOCK_STEPS_PER_SECOND y QRAM_JIT_CACHE_BUDGET_MIB requieren un entero; QRAM_CI_MULSUB32_HOOK requiere ON/OFF.' >&2
    exit 2
fi
if [[ ! "$turn_steps" =~ ^[0-9]+$ || ! "$zero_fill_pages" =~ ^[0-9]+$ ]] ||
   (( turn_steps < 32 || turn_steps > 4096 || zero_fill_pages < 1 || zero_fill_pages > 512 )); then
    printf '%s\n' 'QRAM_WORK_CLOCK_TURN_STEPS requiere 32..4096 y QRAM_ZERO_FILL_BURST_PAGES requiere 1..512.' >&2
    exit 2
fi
root=$(realpath -m "${QRAM_BUILD_DIR:-$(dirname "$source_root")/build-android-qram}")
if [[ "$root" == "$source_root" || "$root" == "$source_root/"* ]]; then
    printf '%s\n' 'QRAM_BUILD_DIR debe estar fuera del checkout para conservar evidencia sin modificar las fuentes.' >&2
    exit 2
fi
mkdir -p -- "$root"
root=$(realpath "$root")
output=${QRAM_APK_OUTPUT:-$root/REVERSE-Windows-QRAM-$version-$abi-local.apk}
if [[ -e "$output" || -L "$output" ]]; then
    printf 'El destino ya existe: %s\n' "$output" >&2
    exit 3
fi
test -d "$(dirname "$output")"
test -r "$android_jar"
test -x "$jdk/bin/javac"
test -x "$llvm/aarch64-linux-android26-clang++"
for tool in aapt2 aapt d8 zipalign apksigner; do test -x "$android_tools/$tool"; done
python3 "$source_root/scripts/verify_deps.py"
mkdir -p "$root/evidence"
evidence=$(mktemp -d "$root/evidence/$version-${source_sha:0:12}.XXXXXXXX")
work=$(mktemp -d "$root/trabajo.XXXXXXXX")
output_stage=
identity_stage=
trap 'rm -rf -- "$work"; if [[ -n "$identity_stage" ]]; then rm -rf -- "$identity_stage"; fi; if [[ -n "$output_stage" ]]; then rm -f -- "$output_stage"; fi' EXIT
package="$work/package-$abi"
native="$work/native-$abi"
suffix=${QRAM_APK_PACKAGE_SUFFIX:-$local_suffix}
if [[ ! "$suffix" =~ ^([.][[:alpha:]_][[:alnum:]_]*)+$ ]]; then
    printf '%s\n' 'QRAM_APK_PACKAGE_SUFFIX inválido.' >&2
    exit 2
fi
crypto_root=${PRIME_OPENSSL_ROOT:-}
tpms_root=${PRIME_LIBTPMS_ROOT:-}
if [[ -z "$crypto_root" && -z "$tpms_root" ]]; then
    bash "$source_root/scripts/build_prime_tpm_dependencies.sh" "$root/tpm-deps" "$ndk"
    crypto_root="$root/tpm-deps/openssl-arm-sdk"
    tpms_root="$root/tpm-deps/libtpms-arm-sdk"
fi
: "${crypto_root:?Falta PRIME_OPENSSL_ROOT}"
: "${tpms_root:?Falta PRIME_LIBTPMS_ROOT}"
crypto_root=$(realpath "$crypto_root")
tpms_root=$(realpath "$tpms_root")

record_native_command() {
    python3 - "$evidence/commands.jsonl" "$@" <<'PY'
import json
from pathlib import Path
import sys

with Path(sys.argv[1]).open('a', encoding='utf-8') as output:
    output.write(json.dumps({'cwd': str(Path.cwd()), 'argv': sys.argv[2:]}) + '\n')
PY
}

configure_native() {
    local command=("$cmake" -S "$app/cpp" -B "$native" -G 'Unix Makefiles'
        "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake"
        "-DANDROID_ABI=$abi" -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
        -DREVERSE_WINDOWS_QRAM_PACKED=ON -DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=ON
        "-DREVERSE_WINDOWS_RAM_BUS_BITS=$ram_bus_bits"
        "-DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=$read_spans"
        "-DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=$vram_bus512"
        "-DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=$work_clock"
        "-DREVERSE_WINDOWS_CI_MULSUB32_HOOK=$ci_hook"
        "-DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=$jit_cache_mib"
        "-DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=$turn_steps"
        "-DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=$zero_fill_pages"
        "${throughput_args[@]}"
        "-DPRIME_OPENSSL_ROOT:PATH=$crypto_root" "-DPRIME_LIBTPMS_ROOT:PATH=$tpms_root")
    record_native_command "${command[@]}"
    PATH="$(dirname "$cmake"):$PATH" "${command[@]}" 2>&1 | tee "$evidence/configure.log"
    cp "$native/CMakeCache.txt" "$native/compile_commands.json" "$evidence/"
    python3 - "$evidence" "$ram_bus_bits" "$read_spans" "$vram_bus512" "${throughput_args[@]}" <<'PY'
import json
from pathlib import Path
import shlex
import sys

evidence = Path(sys.argv[1])
requested_bits, requested_spans, requested_vram = sys.argv[2:5]
throughput_macros = {
    'REVERSE_WINDOWS_ETHER_BULK_RULE_READ': 'MUNDO_X_ETHER_BULK_RULE_READ',
    'REVERSE_WINDOWS_ETHER_DENSE_WRITE_REUSE': 'MUNDO_X_ETHER_DENSE_WRITE_REUSE',
    'REVERSE_WINDOWS_RAM_BUS512_BULK': 'MUNDO_X_RAM_BUS512_BULK',
    **{f'REVERSE_WINDOWS_{name}': f'REVERSE_WINDOWS_{name}' for name in (
        'QSSD_READ_EXTENTS', 'QSSD_REPEAT_HASH', 'QSSD_DIGEST8', 'NVME_PRP_SCRATCH',
        'GPU_CONTIGUOUS_COPY', 'GPU_RESIDENT_PRESENT', 'GPU_READ_VIEW', 'GPU_WRITE_VIEW',
        'VRAM_BUS512_BULK')},
}
requested_throughput = dict(argument[2:].split('=', 1) for argument in sys.argv[5:])
if set(requested_throughput) != set(throughput_macros) or any(
        value not in ('ON', 'OFF') for value in requested_throughput.values()):
    raise SystemExit('Incomplete or invalid throughput configuration')
cache = {}
for line in (evidence / 'CMakeCache.txt').read_text().splitlines():
    if line and not line.startswith(('#', '//')) and ':' in line and '=' in line:
        name, value = line.split('=', 1)
        cache[name.split(':', 1)[0]] = value
expected = {
    'REVERSE_WINDOWS_RAM_BUS_BITS': requested_bits,
    'REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS': requested_spans,
    'REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512': requested_vram,
    'REVERSE_WINDOWS_QRAM_PACKED': 'ON',
    'REVERSE_WINDOWS_QRAM_ISO_REFERENCES': 'ON',
    'CMAKE_BUILD_TYPE': 'Release',
    'ANDROID_ABI': 'arm64-v8a',
    **requested_throughput,
}
for name, value in expected.items():
    if cache.get(name) != value:
        raise SystemExit(f'CMake configuration mismatch: {name}: {cache.get(name)!r} != {value!r}')
bits = int(cache['REVERSE_WINDOWS_RAM_BUS_BITS'])
spans = cache['REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS'] == 'ON'
definitions = {
    'MUNDO_X_RAM_BUS_BITS': bits,
    'MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS': int(spans),
    **{macro: int(cache[name] == 'ON') for name, macro in throughput_macros.items()},
}
commands = json.loads((evidence / 'compile_commands.json').read_text())
if not commands:
    raise SystemExit('Missing native translation units in compile_commands.json')
for entry in commands:
    argv = entry.get('arguments') or shlex.split(entry['command'])
    for name, value in definitions.items():
        values = [arg.split('=', 1)[1] for arg in argv if arg.startswith(f'-D{name}=')]
        if values != [str(value)]:
            raise SystemExit(f'Inconsistent {name} in {entry["file"]}: {values!r}')
    name = 'REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512'
    values = [arg.split('=', 1)[1] for arg in argv if arg.startswith(f'-D{name}=')]
    allowed = [['1']] if requested_vram == 'ON' else [[], ['0']]
    if values not in allowed or f'-D{name}' in argv:
        raise SystemExit(f'Inconsistent {name} in {entry["file"]}: {values!r}')
build_flags = {
    'configuration_source': 'CMakeCache.txt+compile_commands.json',
    'cmake': {name: cache[name] for name in expected},
    'compile_definitions': definitions,
    'vram_bus512_compiled': requested_vram == 'ON',
    'translation_units_verified': len(commands),
    'quantum_ram_authority_translation_units': [
        entry['file'] for entry in commands if Path(entry['file']).name == 'quantum_ram_authority.cpp'
    ],
}
(evidence / 'build-flags.json').write_text(json.dumps(build_flags, indent=2) + '\n')
PY
    "$cmake" --version > "$evidence/cmake-version.txt"
    "$llvm/clang++" --version > "$evidence/compiler-version.txt"
    "$jdk/bin/java" -version > "$evidence/java-version.txt" 2>&1
    cp "$ndk/source.properties" "$evidence/ndk-source.properties"
    cp "$android_tools/source.properties" "$evidence/build-tools-source.properties"
    printf '%s\n' "$source_sha" > "$evidence/build-source.txt"
}

build_native() {
    configure_native
    local command=("$cmake" --build "$native" --parallel "${QRAM_BUILD_JOBS:-4}")
    record_native_command "${command[@]}"
    PATH="$(dirname "$cmake"):$PATH" "${command[@]}" 2>&1 | tee "$evidence/native-build.log"
    cp "$native/libreverse_windows_android.so" "$evidence/libreverse_windows_android.unstripped.so"
    "$llvm/llvm-readelf" -h -lW -SW "$evidence/libreverse_windows_android.unstripped.so" \
        > "$evidence/native-unstripped-elf.txt"
    "$llvm/llvm-nm" --defined-only --demangle "$evidence/libreverse_windows_android.unstripped.so" \
        > "$evidence/native-unstripped-symbols.txt"
}

prepare_apk() {
    mkdir -p "$package"/{generated/com/reversewindows/android,classes,dex,assets}
    python3 - "$source_root" "$package" "$version" "$version_code" "$suffix" "$label" "$source_sha" "$evidence/build-flags.json" <<'PY'
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

repo, stage = map(Path, sys.argv[1:3])
version, version_code, suffix, label, source_sha, build_flags_path = sys.argv[3:]
build_flags = json.loads(Path(build_flags_path).read_text())
ram_bus_bits = int(build_flags['cmake']['REVERSE_WINDOWS_RAM_BUS_BITS'])
read_spans = build_flags['cmake']['REVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS'] == 'ON'
ns = 'http://schemas.android.com/apk/res/android'
ET.register_namespace('android', ns)
manifest = ET.parse(repo / 'android/app/src/main/AndroidManifest.xml')
integration = json.loads((repo / 'config/integration-manifest.json').read_text())
lock = json.loads((repo / 'config/dependencies.lock.json').read_text())
package = integration['application_id'] + suffix
mundo = next(component['commit'] for component in lock['components'] if component['key'] == 'mundo_x')
manifest.getroot().set('package', package)
application = manifest.getroot().find('application')
application.set(f'{{{ns}}}label', label)
application.set(f'{{{ns}}}extractNativeLibs', 'false')
manifest.write(stage / 'AndroidManifest.xml', encoding='utf-8', xml_declaration=True)
(stage / 'generated/com/reversewindows/android/BuildConfig.java').write_text(f'''package com.reversewindows.android;

public final class BuildConfig {{
    public static final boolean DEBUG = false;
    public static final boolean QRAM_LAB = true;
    public static final String APPLICATION_ID = "{package}";
    public static final String VERSION_NAME = "{version}";
    public static final int VERSION_CODE = {version_code};
    public static final String MUNDO_X_SHA = "{mundo}";
}}
''')
(stage / 'assets/build-source.txt').write_text(source_sha + '\n', encoding='utf-8')
build_manifest = {
    'schema': integration['schema'],
    'revision': version,
    'base_revision': integration['qram_release']['base_revision'],
    'integrated_revision': '0.8.0-esp.12.8-qram256-fixes.1',
    'version_name': version,
    'version_code': int(version_code),
    'application_id': package,
    'memory_backend': 'runtime-selected',
    'memory_backends': ['qram-packed', 'qram-seeded'],
    'ram_rule_modes': ['packed', 'seeded'],
    'default_ram_rule_mode': 'seeded',
    'default_ram_seed_hex': '0x0000000000000000',
    'seeded_firmware_zero_prefix_bytes': 1048576,
    'ether_jit_profile': 'safe-lazy-flags-and-chaining-v1',
    'ether_jit_lazy_flags_scope': 'native-register-chains',
    'ether_jit_cache_capacity_per_cpu': 32768,
    'ether_jit_fallback': 'unsupported-block-to-interpreter',
    'qram_pattern_delta_metrics': 'incremental-atomic-counters',
    'diagnostic_capture': 'typed-owner-snapshot',
    'diagnostic_publication': 'scheduled-background-single-thread',
    'console_progress_interval_ms': 700,
    'console_clock': 'host-monotonic-independent',
    'console_publication': 'typed-main-handler',
    'diagnostic_share_preparation': 'background-export-thread',
    'diagnostic_summary_schema': 'reverse-windows-diagnostic-summary-v1',
    'diagnostic_summary_max_chars': 6000,
    'diagnostic_summary_max_utf8_bytes': 8192,
    'ram_bus_bits': ram_bus_bits,
    'ram_bus_bytes': ram_bus_bits // 8,
    'read32_optimized': True,
    'experimental_read_spans_enabled': read_spans,
    'experimental_read_spans_scope': 'generated-rules',
    'experimental_read_spans_max_bytes': 256,
    'qram_packed_session_eligible': False,
    'seeded_session_eligible': read_spans,
    'native_build': build_flags,
    'source_commits': {'prime': source_sha, 'mundo_x': mundo},
    'components_lock': 'dependencies.lock.json',
    'capabilities': [
        'uefi-secure-boot', 'tcg-mor', 'acpi-phat', 'qssd-system-2tb',
        'efi-loader-path-resolution', 'vm-host-deadline-5ms', 'ether-arm64-loop-backedges',
        f'ram-bus-{ram_bus_bits}', 'qram-read32-optimized', 'qram-compact-store-512',
        'qram-runtime-seeded-session', 'qram-seed-64bit-selection',
        'x86-integer-checkpoint', 'thermal-shared-bus-dispatch',
        'nvme-windows-polling-config',
        'noninvasive-guest-memory-peek', 'pe-rsds-bound-bugcheck-capture',
        'bounded-boot-flight-recorder', 'atomic-diagnostic-checkpoints',
        'ether-lazy-flags', 'ether-exact-branch-fusion', 'ether-guarded-block-chaining',
        'ether-cache-32768-per-cpu', 'ether-unsupported-block-fallback',
        'qram-incremental-delta-metrics', 'detached-diagnostic-publication',
        'independent-console-progress', 'bounded-diagnostic-summary',
    ] + integration['qram_release']['capabilities'],
    'validation': {'windows_full_installation': 'requires-real-guest-validation'}
}
if read_spans:
    build_manifest['capabilities'].append('qram-generated-rule-read-spans-experimental')
(stage / 'assets/integration-manifest.json').write_text(
    json.dumps(build_manifest, indent=2) + '\n', encoding='utf-8')
PY
    cp "$source_root/config/dependencies.lock.json" "$package/assets/"
    cp "$package/assets/integration-manifest.json" "$package/assets/dependencies.lock.json" "$evidence/"
    cp "$app/assets/prime-ntfs-2tb.rwntfs" "$app/assets/prime-esp-2tb.rwfat" "$package/assets/"
    if [[ -n "$crypto_root" ]]; then
        mkdir -p "$package/assets/third-party"
        cp "${QRAM_OPENSSL_LICENSE:-$crypto_root/share/licenses/openssl/LICENSE.txt}" \
            "$package/assets/third-party/OpenSSL-LICENSE.txt"
        (cd "$crypto_root/lib" && sha256sum libcrypto.a) > "$package/assets/third-party/crypto-binaries.sha256"
    fi
    if [[ -n "$tpms_root" ]]; then
        cp "${QRAM_LIBTPMS_LICENSE:-$tpms_root/share/licenses/libtpms/LICENSE}" \
            "$package/assets/third-party/libtpms-LICENSE.txt"
        (cd "$tpms_root/lib" && sha256sum libtpms.a) >> "$package/assets/third-party/crypto-binaries.sha256"
    fi
    "$android_tools/aapt2" compile --dir "$app/res" -o "$package/resources.zip"
    "$android_tools/aapt2" link -o "$package/resources.apk" --manifest "$package/AndroidManifest.xml" \
        -I "$android_jar" -A "$package/assets" --java "$package/generated" --custom-package com.reversewindows.android \
        --min-sdk-version 26 --target-sdk-version 35 --version-name "$version" \
        --version-code "$version_code" -0 rwntfs -0 rwfat "$package/resources.zip"
    mapfile -t java_files < <(find "$app/java" "$package/generated" -type f -name '*.java' -print | LC_ALL=C sort)
    mkdir -p "$package/jni-headers"
    "$jdk/bin/javac" --release 17 -encoding UTF-8 -cp "$android_jar" -d "$package/classes" \
        -h "$package/jni-headers" "${java_files[@]}"
    "$jdk/bin/jar" --create --file "$package/classes.jar" -C "$package/classes" .
    JAVA_HOME="$jdk" "$android_tools/d8" --min-api 26 --lib "$android_jar" --output "$package/dex" "$package/classes.jar"
}

verify_jni_signatures() {
    local header="$package/jni-headers/com_reversewindows_android_NativeMachine.h"
    test -s "$header"
    cp "$header" "$evidence/NativeMachine-jni.h"
    # Compile the native definitions against the declarations generated from
    # these Java sources. Symbol names alone cannot detect JNI argument drift.
    python3 - "$native/compile_commands.json" "$header" "$evidence" <<'PY'
import json
from pathlib import Path
import shlex
import subprocess
import sys

commands_path, header, evidence_path = sys.argv[1:]
evidence = Path(evidence_path)
entries = [entry for entry in json.loads(Path(commands_path).read_text())
           if Path(entry['file']).name == 'native_machine.cpp']
if len(entries) != 1:
    raise SystemExit('Expected exactly one native_machine.cpp for JNI validation')
entry = entries[0]
original = entry.get('arguments') or shlex.split(entry['command'])
argv = []
skip = False
for arg in original:
    if skip:
        skip = False
    elif arg == '-o':
        skip = True
    elif arg != '-c':
        argv.append(arg)
argv += ['-fsyntax-only', '-include', header]
with (evidence / 'commands.jsonl').open('a', encoding='utf-8') as out:
    out.write(json.dumps({'cwd': entry['directory'], 'argv': argv, 'purpose': 'jni-signature-check'}) + '\n')
with (evidence / 'jni-signatures.log').open('w', encoding='utf-8') as out:
    result = subprocess.run(argv, cwd=entry['directory'], stdout=out, stderr=subprocess.STDOUT)
if result.returncode:
    raise SystemExit('Java/native JNI signatures failed verification; see jni-signatures.log')
(evidence / 'jni-signatures.json').write_text(json.dumps({
    'passed': True, 'declarations': 'javac-generated', 'native_source': entry['file'],
    'compiler': argv[0], 'runtime_executed': False,
}, indent=2) + '\n')
PY
}

load_local_signing_identity() {
    local state=${QRAM_SIGNING_STATE_DIR:-$root/.firma-recuperada}
    if [[ ! -e "$state" ]]; then
        mkdir -m 700 -- "$state" || [[ -d "$state" ]]
    fi
    if [[ -L "$state" || ! -d "$state" || ! -O "$state" || "$(stat -c '%a' -- "$state")" != 700 ]]; then
        printf '%s\n' 'El directorio de firma debe ser propio, privado y tener permisos 700.' >&2
        exit 2
    fi

    local lock_fd
    exec {lock_fd}>"$state/lock"
    flock "$lock_fd"
    if [[ ! -d "$state/identidad" ]]; then
        identity_stage=$(mktemp -d "$state/.identidad.XXXXXXXX")
        (
            umask 077
            python3 -c 'import secrets; print(secrets.token_urlsafe(24))' > "$identity_stage/clave.txt"
            IFS= read -r QRAM_SIGNING_PASSWORD < "$identity_stage/clave.txt"
            export QRAM_SIGNING_PASSWORD
            "$jdk/bin/keytool" -genkeypair -noprompt -storetype PKCS12 \
                -keystore "$identity_stage/firma.p12" -alias qram-recuperada \
                -dname 'CN=REVERSE Windows QRAM Recuperada' -keyalg RSA -keysize 3072 \
                -validity 3650 -storepass:env QRAM_SIGNING_PASSWORD -keypass:env QRAM_SIGNING_PASSWORD
        )
        mv -T -- "$identity_stage" "$state/identidad"
        identity_stage=
    fi
    IFS= read -r QRAM_SIGNING_PASSWORD < "$state/identidad/clave.txt"
    keystore="$state/identidad/firma.p12"
    alias=qram-recuperada
    export QRAM_SIGNING_PASSWORD
    export QRAM_SIGNING_KEY_PASSWORD="$QRAM_SIGNING_PASSWORD"
    exec {lock_fd}>&-
}

sign_apk() {
    local keystore=${QRAM_KEYSTORE:-}
    local alias=${QRAM_KEY_ALIAS:-}
    if [[ -z "$keystore" ]]; then
        if [[ "$suffix" != "$local_suffix" ]]; then
            printf '%s\n' 'Cambiar el sufijo del paquete requiere QRAM_KEYSTORE y QRAM_KEY_ALIAS.' >&2
            exit 2
        fi
        load_local_signing_identity
    else
        test -r "$keystore"
        : "${alias:?Falta QRAM_KEY_ALIAS}"
        : "${QRAM_SIGNING_PASSWORD:?Define QRAM_SIGNING_PASSWORD en el entorno}"
        export QRAM_SIGNING_PASSWORD
    fi
    export QRAM_SIGNING_KEY_PASSWORD=${QRAM_SIGNING_KEY_PASSWORD:-$QRAM_SIGNING_PASSWORD}
    "$android_tools/zipalign" -f -P 16 4 "$package/unsigned.apk" "$package/aligned.apk"
    JAVA_HOME="$jdk" "$android_tools/apksigner" sign --ks "$keystore" --ks-key-alias "$alias" \
        --ks-pass env:QRAM_SIGNING_PASSWORD --key-pass env:QRAM_SIGNING_KEY_PASSWORD --min-sdk-version 26 \
        --v1-signing-enabled false --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
        --out "$package/signed.apk" "$package/aligned.apk"
    unset QRAM_SIGNING_PASSWORD QRAM_SIGNING_KEY_PASSWORD
    "$android_tools/zipalign" -c -P 16 4 "$package/signed.apk"
    JAVA_HOME="$jdk" "$android_tools/apksigner" verify --verbose --print-certs "$package/signed.apk" \
        | tee "$evidence/apk-signature.txt"
    "$android_tools/aapt" dump badging "$package/signed.apk" > "$package/manifiesto.txt"
    grep -F "versionCode='$version_code' versionName='$version'" "$package/manifiesto.txt"
    grep -Fx "native-code: '$abi'" "$package/manifiesto.txt"
    cp "$package/manifiesto.txt" "$evidence/apk-manifest.txt"
    check_source
    output_stage=$(mktemp "${output}.tmp.XXXXXXXX")
    cp -- "$package/signed.apk" "$output_stage"
    ln -T -- "$output_stage" "$output"
    sha256sum "$output" | tee "$evidence/apk.sha256"
    printf 'Evidencia nativa: %s\n' "$evidence"
}

assemble_apk() {
    mkdir -p "$package/lib/$abi"
    cp "$package/resources.apk" "$package/unsigned.apk"
    cp "$package/dex/classes.dex" "$package/classes.dex"
    "$llvm/llvm-strip" --strip-unneeded -o "$package/lib/$abi/libreverse_windows_android.so" \
        "$native/libreverse_windows_android.so"
    "$llvm/llvm-readelf" -h -lW "$package/lib/$abi/libreverse_windows_android.so" > "$package/elf.txt"
    if [[ "$abi" == arm64-v8a ]]; then
        grep -E 'Machine:[[:space:]]+AArch64$' "$package/elf.txt"
        awk '$1 == "LOAD" { load = 1; if ($NF != "0x4000") invalid = 1 }
             END { exit !load || invalid }' "$package/elf.txt"
    fi
    cp "$package/elf.txt" "$evidence/native-packaged-elf.txt"
    cp "$package/lib/$abi/libreverse_windows_android.so" "$evidence/libreverse_windows_android.packaged.so"
    (cd "$evidence" && sha256sum CMakeCache.txt compile_commands.json build-flags.json \
        libreverse_windows_android.unstripped.so libreverse_windows_android.packaged.so > native.sha256)
    (cd "$package" && zip -q -0 unsigned.apk classes.dex "lib/$abi/libreverse_windows_android.so")
    sign_apk
}

build_native
prepare_apk
verify_jni_signatures
assemble_apk
