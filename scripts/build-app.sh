#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
BUILD_TOOLS_VER="${ANDROID_BUILD_TOOLS_VERSION:-35.0.0}"
BT="$SDK/build-tools/$BUILD_TOOLS_VER"
ANDROID_JAR="$SDK/platforms/android-35/android.jar"
BUILD="$REPO_ROOT/build/android"
OUT_APK="$REPO_ROOT/build/servicemode-debug.apk"
KS="$REPO_ROOT/build/debug.keystore"

if [ ! -f "$ANDROID_JAR" ]; then
  echo "ERROR: android.jar not found at $ANDROID_JAR (set ANDROID_HOME / ANDROID_SDK_ROOT)" >&2
  exit 1
fi

rm -rf "$BUILD"
mkdir -p "$BUILD/proto-classes" "$BUILD/proto-test-classes" "$BUILD/gen" "$BUILD/app-classes" "$BUILD/dex"

echo "=== 1. Compile & run :protocol JVM unit tests ==="
javac -source 17 -target 17 -Xlint:all -d "$BUILD/proto-classes" \
  "$REPO_ROOT"/android/protocol/src/main/java/dev/servicemode/protocol/*.java
javac -source 17 -target 17 -cp "$BUILD/proto-classes" -d "$BUILD/proto-test-classes" \
  "$REPO_ROOT"/android/protocol/src/test/java/dev/servicemode/protocol/*.java
java -cp "$BUILD/proto-classes:$BUILD/proto-test-classes" dev.servicemode.protocol.ProtocolTests

USE_LINUX_BT=0
if [ -x "$BT/aapt2" ] && [ -x "$BT/zipalign" ]; then
  USE_LINUX_BT=1
fi

echo "=== 2. Compile Android resources with aapt2 ==="
if [ "$USE_LINUX_BT" -eq 1 ]; then
  "$BT/aapt2" compile --dir "$REPO_ROOT/android/app/src/main/res" -o "$BUILD/res.zip"
  "$BT/aapt2" link \
    -I "$ANDROID_JAR" \
    --manifest "$REPO_ROOT/android/app/src/main/AndroidManifest.xml" \
    --java "$BUILD/gen" \
    -o "$BUILD/res-only.apk" \
    "$BUILD/res.zip"
else
  WIN_REPO="$(wslpath -w "$REPO_ROOT")"
  WIN_BUILD="$(wslpath -w "$BUILD")"
  WIN_ANDROID_JAR="$(wslpath -w "$ANDROID_JAR")"
  "$BT/aapt2.exe" compile --dir "$WIN_REPO\\android\\app\\src\\main\\res" -o "$WIN_BUILD\\res.zip"
  "$BT/aapt2.exe" link \
    -I "$WIN_ANDROID_JAR" \
    --manifest "$WIN_REPO\\android\\app\\src\\main\\AndroidManifest.xml" \
    --java "$WIN_BUILD\\gen" \
    -o "$WIN_BUILD\\res-only.apk" \
    "$WIN_BUILD\\res.zip"
fi

echo "=== 3. Compile :transport + :app Java 17 sources ==="
javac -source 17 -target 17 -cp "$ANDROID_JAR:$BUILD/proto-classes" -d "$BUILD/app-classes" \
  "$REPO_ROOT"/android/transport/src/main/java/dev/servicemode/transport/*.java \
  "$REPO_ROOT"/android/app/src/main/java/dev/servicemode/aosp/*.java \
  "$BUILD"/gen/dev/servicemode/aosp/R.java

echo "=== 4. DEX with d8 ==="
jar cf "$BUILD/all-classes.jar" -C "$BUILD/proto-classes" . -C "$BUILD/app-classes" .
if [ "$USE_LINUX_BT" -eq 1 ]; then
  "$BT/d8" --min-api 28 --lib "$ANDROID_JAR" --output "$BUILD/dex" "$BUILD/all-classes.jar"
else
  WIN_BUILD="$(wslpath -w "$BUILD")"
  WIN_ANDROID_JAR="$(wslpath -w "$ANDROID_JAR")"
  WIN_DEX_DIR="$(wslpath -w "$BUILD/dex")"
  WIN_ALL_JAR="$(wslpath -w "$BUILD/all-classes.jar")"
  cmd.exe /c "$(wslpath -w "$BT/d8.bat")" --min-api 28 --lib "$WIN_ANDROID_JAR" --output "$WIN_DEX_DIR" "$WIN_ALL_JAR"
fi

echo "=== 5. Package, zipalign, and sign debug APK ==="
cp "$BUILD/res-only.apk" "$BUILD/unsigned.apk"
(cd "$BUILD/dex" && zip -u "$BUILD/unsigned.apk" classes.dex)
if [ "$USE_LINUX_BT" -eq 1 ]; then
  "$BT/zipalign" -f -p 4 "$BUILD/unsigned.apk" "$BUILD/aligned.apk"
else
  WIN_BUILD="$(wslpath -w "$BUILD")"
  "$BT/zipalign.exe" -f -p 4 "$WIN_BUILD\\unsigned.apk" "$WIN_BUILD\\aligned.apk"
fi

if [ ! -f "$KS" ]; then
  keytool -genkeypair -v \
    -keystore "$KS" \
    -storepass android -keypass android \
    -alias servicemode_debug \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=ServiceMode Debug,O=AospSamsungServiceMode,C=US" >/dev/null 2>&1
fi

java -jar "$BT/lib/apksigner.jar" sign \
  --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --ks-key-alias servicemode_debug \
  --out "$OUT_APK" "$BUILD/aligned.apk"

java -jar "$BT/lib/apksigner.jar" verify --print-certs "$OUT_APK" | grep -E "SHA-256 digest|Verifies" || true
ls -lh "$OUT_APK"
sha256sum "$OUT_APK"
