#!/usr/bin/env bash
# Android test fixture. This APK is a separate CI artifact and is not part of Prime PC.
set -euo pipefail
root="$RUNNER_TEMP/pc-instrument"
prime="$RUNNER_TEMP/laplace-v11/Fuentes/Prime"
tool="$ANDROID_HOME/build-tools/35.0.0"
jar="$ANDROID_HOME/platforms/android-35/android.jar"
state="$RUNNER_TEMP/android-prime-pc/.firma-recuperada/identidad"
mkdir -p "$root/assets" "$root/classes" "$root/dex"
g++ -std=c++17 -O1 -I"$prime/src" -I"$prime/deps/Virtual-qSSD-/include" \
    -I"$prime/deps/mundo-X/native/include" -I"$prime/deps/mundo-X/pc-android/native" \
    etapa1/pc/tests/seed.cpp -pthread -lz -o "$root/seed"
"$root/seed" "$root/assets/consent.rqvd"
javac --release 17 -cp "$jar" -d "$root/classes" etapa1/pc/tests/Seed.java
cd "$root"
target=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["application_id"])' "$GITHUB_WORKSPACE/entrega/integration-manifest.json")
[[ "$target" =~ ^com\.reversewindows\.android\.eter\.primepc[0-9]+$ ]]
cat > AndroidManifest.xml <<XML
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="test.primepc">
  <instrumentation android:name="test.primepc.Seed" android:targetPackage="$target" />
  <application android:testOnly="true" android:hasCode="true" />
</manifest>
XML
"$tool/aapt2" link -o test.apk --manifest AndroidManifest.xml -I "$jar" --min-sdk-version 26 --target-sdk-version 35 -A assets
"$tool/d8" --min-api 26 --lib "$jar" --output dex classes/test/primepc/Seed.class
(cd dex && zip -q ../test.apk classes.dex)
"$tool/zipalign" -f 4 test.apk aligned.apk
"$tool/apksigner" sign --ks "$state/firma.p12" --ks-pass "file:$state/clave.txt" --out "$GITHUB_WORKSPACE/seed-avd.apk" aligned.apk
