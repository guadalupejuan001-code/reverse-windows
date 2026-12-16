#!/usr/bin/env bash
set -euo pipefail

if (( $# < 1 || $# > 2 )); then
  printf '%s\n' 'Usage: bash scripts/build_prime_tpm_dependencies.sh BUILD_DIR [ANDROID_NDK_ROOT]' >&2
  exit 2
fi
if (( $# == 2 )); then
  ndk=$(cd "$2" && pwd)
fi

mkdir -p "$1"
build_dir=$(cd "$1" && pwd)
jobs=${PRIME_BUILD_JOBS:-6}
tpms_version=0.10.2
openssl_version=3.5.9
tpms_sha=edac03680f8a4a1c5c1d609a10e3f41e1a129e38ff5158f0c8deaedc719fb127
openssl_sha=603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a

download_source() {
  local url=$1 archive=$2 sha=$3
  if [[ ! -f "$archive" ]]; then
    curl --fail --location --silent --show-error --retry 2 "$url" --output "$archive.tmp"
    mv "$archive.tmp" "$archive"
  fi
  printf '%s  %s\n' "$sha" "$archive" | sha256sum --check
}

cd "$build_dir"
download_source "https://codeload.github.com/stefanberger/libtpms/tar.gz/refs/tags/v$tpms_version" \
  "libtpms-$tpms_version.tar.gz" "$tpms_sha"
if [[ ! -d "libtpms-$tpms_version" ]]; then
  tar -xf "libtpms-$tpms_version.tar.gz"
  # Android Bionic omits the historical BSD index() alias.
  sed -i 's/\bindex(/strchr(/g' "libtpms-$tpms_version/src/tpm2/RuntimeProfile.c"
fi
if [[ ! -x "libtpms-$tpms_version/configure" ]]; then
  (
    cd "libtpms-$tpms_version"
    NOCONFIGURE=1 ./autogen.sh
  )
fi

if (( $# == 2 )); then
  ndk_bin="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin"
  openssl_prefix="$build_dir/openssl-arm-sdk"
  tpms_prefix="$build_dir/libtpms-arm-sdk"
  download_source "https://github.com/openssl/openssl/releases/download/openssl-$openssl_version/openssl-$openssl_version.tar.gz" \
    "openssl-$openssl_version.tar.gz" "$openssl_sha"
  if [[ ! -d "openssl-$openssl_version" ]]; then
    tar -xf "openssl-$openssl_version.tar.gz"
  fi
  mkdir -p openssl-arm-build libtpms-arm-build
  (
    cd openssl-arm-build
    export ANDROID_NDK_ROOT="$ndk"
    export PATH="$ndk_bin:$PATH"
    "../openssl-$openssl_version/Configure" android-arm64 -D__ANDROID_API__=26 \
      no-shared no-tests no-apps no-docs no-module --prefix="$openssl_prefix" --libdir=lib
    make -j"$jobs" build_libs
    make install_dev
  )
  cd libtpms-arm-build
  export CC="$ndk_bin/aarch64-linux-android26-clang" AR="$ndk_bin/llvm-ar"
  export RANLIB="$ndk_bin/llvm-ranlib" STRIP="$ndk_bin/llvm-strip"
  export CPPFLAGS="-I$openssl_prefix/include" LDFLAGS="-L$openssl_prefix/lib"
  configure_host=(--build=x86_64-linux-gnu --host=aarch64-linux-android)
  install -D -m 644 "$build_dir/openssl-$openssl_version/LICENSE.txt" \
    "$openssl_prefix/share/licenses/openssl/LICENSE.txt"
else
  openssl_prefix="$build_dir/openssl-host-sdk"
  tpms_prefix="$build_dir/libtpms-host-sdk"
  openssl_include=$(pkg-config --variable=includedir openssl)
  openssl_lib=$(pkg-config --variable=libdir openssl)
  mkdir -p "$openssl_prefix/include" "$openssl_prefix/lib" libtpms-host-build
  ln -sfn "$openssl_include/openssl" "$openssl_prefix/include/openssl"
  ln -sfn "$openssl_lib/libcrypto.a" "$openssl_prefix/lib/libcrypto.a"
  cd libtpms-host-build
  configure_host=()
fi

CFLAGS='-O2 -fPIC' "../libtpms-$tpms_version/configure" "${configure_host[@]}" \
  --with-tpm2 --without-tpm1 --with-openssl --disable-shared --enable-static \
  --prefix="$tpms_prefix" --libdir="$tpms_prefix/lib"
make -C src -j"$jobs" libtpms.la
make -C src install-libLTLIBRARIES
make -C include install
install -D -m 644 "$build_dir/libtpms-$tpms_version/LICENSE" "$tpms_prefix/share/licenses/libtpms/LICENSE"
printf 'PRIME_OPENSSL_ROOT=%s\nPRIME_LIBTPMS_ROOT=%s\n' "$openssl_prefix" "$tpms_prefix"
