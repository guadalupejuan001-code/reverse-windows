#!/usr/bin/env bash
set -euo pipefail
export ANDROID_SDK_ROOT="$ANDROID_HOME" ANDROID_NDK_ROOT="$ANDROID_HOME/ndk/27.2.12479018"
export QRAM_CMAKE="$ANDROID_HOME/cmake/3.22.1/bin/cmake"
export QRAM_RAM_BUS_BITS=512 QRAM_EXPERIMENTAL_RAM_READ_SPANS=OFF QRAM_EXPERIMENTAL_VRAM_BUS512=ON QRAM_BUILD_JOBS=4
export QRAM_RAM_BUS512_BULK=ON QRAM_VRAM_BUS512_BULK=ON
export QRAM_ETHER_BULK_RULE_READ=ON QRAM_ETHER_DENSE_WRITE_REUSE=ON QRAM_QSSD_READ_EXTENTS=ON QRAM_QSSD_REPEAT_HASH=OFF
export QRAM_NVME_PRP_SCRATCH=ON QRAM_GPU_CONTIGUOUS_COPY=OFF QRAM_GPU_RESIDENT_PRESENT=ON
export QRAM_QSSD_DIGEST8=ON QRAM_GPU_READ_VIEW=ON QRAM_GPU_WRITE_VIEW=ON
export QRAM_WORK_CLOCK_STEPS_PER_SECOND=128000000 QRAM_CI_MULSUB32_HOOK=ON QRAM_JIT_CACHE_BUDGET_MIB=512
export QRAM_ZERO_FILL_BURST_PAGES=64 QRAM_WORK_CLOCK_TURN_STEPS=4096
export QRAM_BUILD_DIR="$RUNNER_TEMP/android-ubuntu"
mkdir -p entrega
export QRAM_APK_OUTPUT="$PWD/entrega/Terminal-X-Ubuntu-arm64-v8a.apk"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
# La compilación local usa su identidad Android fuera del repositorio.
# En CI la identidad de prueba vive sólo en el runner y nunca se exporta.
bash "$prime/scripts/construir-apk.sh" "$prime"
tools="$ANDROID_HOME/build-tools/35.0.0"
apk="$QRAM_APK_OUTPUT"
"$tools/apksigner" verify --verbose --print-certs "$apk" > entrega/firma-publica.txt
"$tools/zipalign" -c -P 16 4 "$apk"
"$tools/aapt" dump badging "$apk" > entrega/manifest.txt
grep -F "package: name='com.reversewindows.android.eter.terminalx.ubuntu.c08' versionCode='5'" entrega/manifest.txt
grep -F "application-label:'Terminal-X Ubuntu C08'" entrega/manifest.txt
grep -F 'TerminalActivity' entrega/manifest.txt
unzip -p "$apk" assets/linux/terminal-x.iso | cmp - iso/ubuntu.iso
unzip -p "$apk" assets/integration-manifest.json > entrega/integration-manifest.json
unzip -p "$apk" assets/dependencies.lock.json > entrega/dependencies.lock.json
cp iso/{kernel.sha256,paquetes.tsv,c08.txt} entrega/
cp iso/SHA256SUMS entrega/ISO.sha256
(cd entrega && sha256sum *.apk | tee SHA256SUMS)
