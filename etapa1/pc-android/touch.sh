#!/usr/bin/env bash
# Standalone Android test runner, created only on the disposable AVD runner.
set -euo pipefail
src="$(dirname "$(realpath "$0")")/Finger.java"
tool="$(find "$ANDROID_HOME/build-tools" -mindepth 1 -maxdepth 1 -type d | sort -V | tail -1)"
jar="$(find "$ANDROID_HOME/platforms" -name android.jar | sort -V | tail -1)"
tmp="$(mktemp -d)"
cd "$tmp"
mkdir classes dex
javac --release 11 -cp "$jar" -d classes "$src"
cat > AndroidManifest.xml <<'XML'
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="test.primepc.touch">
  <instrumentation android:name=".Finger" android:targetPackage="test.primepc.touch"/>
  <application android:testOnly="true" android:hasCode="true"/>
</manifest>
XML
"$tool/aapt2" link -o test.apk --manifest AndroidManifest.xml -I "$jar" --min-sdk-version 26 --target-sdk-version 30
"$tool/d8" --min-api 26 --lib "$jar" --output dex classes/test/primepc/touch/Finger.class
(cd dex && zip -q ../test.apk classes.dex)
"$tool/zipalign" -f 4 test.apk aligned.apk
export ONLY_FOR_AVD="$(openssl rand -hex 16)"
keytool -genkeypair -alias test -keystore avd.p12 -storepass:env ONLY_FOR_AVD -keyalg RSA -dname 'CN=AVD' -validity 1
"$tool/apksigner" sign --ks avd.p12 --ks-pass env:ONLY_FOR_AVD --out finger.apk aligned.apk
adb install -t finger.apk
