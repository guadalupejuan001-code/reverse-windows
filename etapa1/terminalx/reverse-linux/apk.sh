#!/usr/bin/env bash
# Compila la APK «franky» (arm64): la IA por fuera y la máquina con Reverse Linux por dentro.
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
export QRAM_BUILD_DIR="$RUNNER_TEMP/android-reverse-linux"
export QRAM_APK_LABEL="franky" QRAM_APK_PACKAGE_SUFFIX=".franky"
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
export QRAM_APK_OUTPUT="$PWD/entrega/franky-arm64.apk"
prime="${PRIME:-$RUNNER_TEMP/laplace-v11/Fuentes/Prime}"
# Traductor DirectX Mundo X para el teléfono: motores DirectX nativos (D3D9, D3D11, DXGI, D3D12) + tarjeta (libmundox_dx.so).
export QRAM_EXTRA_NATIVE_DIR="$RUNNER_TEMP/mundox-dx-lib"
# Controlador gráfico Mundo X (y las piezas que lo abren en Android).
bash "$prime/src/puente/mundox_gpu/construir-android.sh" "$QRAM_EXTRA_NATIVE_DIR" "$RUNNER_TEMP/mundox-gpu"
bash "$prime/src/puente/mundox_dx/construir-android.sh" "$QRAM_EXTRA_NATIVE_DIR" "$RUNNER_TEMP/mundox-dx"
bash "$prime/scripts/construir-apk.sh" "$prime"
tools="$ANDROID_HOME/build-tools/35.0.0"
apk="$QRAM_APK_OUTPUT"
"$tools/apksigner" verify --verbose --print-certs "$apk" > entrega/firma-publica.txt
"$tools/zipalign" -c -P 16 4 "$apk"
"$tools/aapt" dump badging "$apk" > entrega/manifest.txt
grep -F "package: name='com.reversewindows.android.eter.franky'" entrega/manifest.txt
grep -F "application-label:'franky'" entrega/manifest.txt
grep -F "launchable-activity: name='com.reversewindows.android.FrankyActivity'" entrega/manifest.txt
for f in franky-puente.py instalar.sh FRANKY-53.sh poppler-utils.deb; do unzip -l "$apk" "assets/franky/$f" | grep -q "assets/franky/$f"; done
! unzip -l "$apk" | grep -q 'assets/linux/terminal-x.iso'
for f in libmundox_dx.so libdxvk_d3d11.so libdxvk_dxgi.so libdxvk_d3d9.so libvkd3d-proton-d3d12.so libvkd3d-proton-d3d12core.so libvulkan_mundox.so libmundox_vulkan.so libhook_impl.so libmain_hook.so; do unzip -l "$apk" "lib/arm64-v8a/$f" | grep -q "lib/arm64-v8a/$f"; done
unzip -p "$apk" assets/integration-manifest.json > entrega/integration-manifest.json
(cd entrega && sha256sum *.apk | tee SHA256SUMS)
