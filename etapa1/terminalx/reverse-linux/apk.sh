#!/usr/bin/env bash
# Compila la APK de la máquina de Reverse Linux (arm64), con los mismos ajustes que Terminal-X.
set -euo pipefail
export ANDROID_SDK_ROOT="$ANDROID_HOME" ANDROID_NDK_ROOT="$ANDROID_HOME/ndk/27.2.12479018"
export QRAM_CMAKE="$ANDROID_HOME/cmake/3.22.1/bin/cmake"
export QRAM_RAM_BUS_BITS=512 QRAM_EXPERIMENTAL_RAM_READ_SPANS=OFF QRAM_EXPERIMENTAL_VRAM_BUS512=ON QRAM_BUILD_JOBS=4
export QRAM_RAM_BUS512_BULK=ON QRAM_VRAM_BUS512_BULK=ON
export QRAM_ETHER_BULK_RULE_READ=ON QRAM_ETHER_DENSE_WRITE_REUSE=ON QRAM_QSSD_READ_EXTENTS=ON QRAM_QSSD_REPEAT_HASH=OFF
export QRAM_NVME_PRP_SCRATCH=ON QRAM_GPU_CONTIGUOUS_COPY=OFF QRAM_GPU_RESIDENT_PRESENT=ON
export QRAM_QSSD_DIGEST8=ON QRAM_GPU_READ_VIEW=ON QRAM_GPU_WRITE_VIEW=ON
export QRAM_WORK_CLOCK_STEPS_PER_SECOND=128000000 QRAM_CI_MULSUB32_HOOK=ON QRAM_JIT_CACHE_BUDGET_MIB=512
export QRAM_ZERO_FILL_BURST_PAGES=64 QRAM_WORK_CLOCK_TURN_STEPS=512
export QRAM_BUILD_DIR="$RUNNER_TEMP/android-reverse-linux"
export QRAM_APK_LABEL="Reverse Linux" QRAM_APK_PACKAGE_SUFFIX=".reverse.linux"
# Paquete propio (convive con Terminal-X): firma propia. La llave vive solo en el runner y en la caché de
# Actions del repo (para que cada versión nueva se instale encima de la anterior); nunca en el repositorio.
llave="$HOME/.reverse-linux/firma.p12"
export QRAM_SIGNING_PASSWORD="${QRAM_SIGNING_PASSWORD:-reverse-linux-runner}" QRAM_KEY_ALIAS=reverse-linux
if [[ ! -f "$llave" ]]; then
  mkdir -p "$(dirname "$llave")"
  keytool -genkeypair -noprompt -storetype PKCS12 -keystore "$llave" -alias "$QRAM_KEY_ALIAS" -keyalg RSA -keysize 3072 \
    -validity 10000 -storepass "$QRAM_SIGNING_PASSWORD" -dname "CN=Reverse Linux, O=Reverse, C=MX"
fi
export QRAM_KEYSTORE="$llave"
mkdir -p entrega
export QRAM_APK_OUTPUT="$PWD/entrega/Reverse-Linux-maquina-arm64.apk"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
bash "$prime/scripts/construir-apk.sh" "$prime"
tools="$ANDROID_HOME/build-tools/35.0.0"
apk="$QRAM_APK_OUTPUT"
"$tools/apksigner" verify --verbose --print-certs "$apk" > entrega/firma-publica.txt
"$tools/zipalign" -c -P 16 4 "$apk"
"$tools/aapt" dump badging "$apk" > entrega/manifest.txt
grep -F "package: name='com.reversewindows.android.eter.reverse.linux'" entrega/manifest.txt
grep -F "application-label:'Reverse Linux'" entrega/manifest.txt
grep -F 'TerminalActivity' entrega/manifest.txt
! unzip -l "$apk" | grep -q 'assets/linux/terminal-x.iso'
unzip -p "$apk" assets/integration-manifest.json > entrega/integration-manifest.json
(cd entrega && sha256sum *.apk | tee SHA256SUMS)
