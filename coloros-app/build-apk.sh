#!/usr/bin/env bash
set -euo pipefail

APP_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$APP_DIR/.." && pwd)"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
if [ ! -d "$SDK" ] && [ -d "$HOME/Library/Android/sdk" ]; then
  SDK="$HOME/Library/Android/sdk"
fi
BUILD_TOOLS_VER="${ANDROID_BUILD_TOOLS:-35.0.0}"
API_LEVEL="${ANDROID_API_LEVEL:-35}"
BT="$SDK/build-tools/$BUILD_TOOLS_VER"
PLATFORM_JAR="$SDK/platforms/android-$API_LEVEL/android.jar"

if [ -z "${JAVA_HOME:-}" ]; then
  for cand in \
    /opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home \
    /opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home \
    /opt/homebrew/opt/openjdk/libexec/openjdk.jdk/Contents/Home \
    /usr/lib/jvm/java-21-openjdk-amd64 \
    /usr/lib/jvm/java-17-openjdk-amd64; do
    if [ -x "$cand/bin/javac" ]; then
      export JAVA_HOME="$cand"
      export PATH="$JAVA_HOME/bin:$PATH"
      break
    fi
  done
fi

BUILD_DIR="$REPO_ROOT/build/coloros-app/tmp"
OUT_DIR="$REPO_ROOT/build/coloros-app"
KEYSTORE="${KEYSTORE:-$OUT_DIR/opd2409-dev.jks}"
KEYSTORE_PASS="${KEYSTORE_PASS:-opd2409dev}"
OUT_APK="$OUT_DIR/OPD2409-UbuntuSwitcher.apk"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR/res_flat" "$BUILD_DIR/gen" "$BUILD_DIR/classes" "$BUILD_DIR/dex" "$OUT_DIR"

# 1. Compile resources with aapt2
"$BT/aapt2" compile --dir "$APP_DIR/res" -o "$BUILD_DIR/res_flat/resources.zip"

# 2. Link resources + manifest -> base APK + R.java
"$BT/aapt2" link \
  -I "$PLATFORM_JAR" \
  --manifest "$APP_DIR/AndroidManifest.xml" \
  --java "$BUILD_DIR/gen" \
  -o "$BUILD_DIR/unsigned.apk" \
  "$BUILD_DIR/res_flat/resources.zip"

# 3. Compile Java sources against android-35
javac --release 11 \
  -classpath "$PLATFORM_JAR" \
  -d "$BUILD_DIR/classes" \
  "$BUILD_DIR/gen/com/opd2409/ubuntuboot/R.java" \
  "$APP_DIR/src/com/opd2409/ubuntuboot/MainActivity.java" \
  "$APP_DIR/src/com/opd2409/ubuntuboot/UbuntuTileService.java"

# 4. Dex with d8
find "$BUILD_DIR/classes" -name '*.class' -print0 | xargs -0 \
  "$BT/d8" --min-api 31 --lib "$PLATFORM_JAR" --output "$BUILD_DIR/dex"

# 5. Add classes.dex into APK
(cd "$BUILD_DIR/dex" && zip -q -u "$BUILD_DIR/unsigned.apk" classes.dex)

# 6. Zipalign
"$BT/zipalign" -f -p 4 "$BUILD_DIR/unsigned.apk" "$BUILD_DIR/aligned.apk"

# 7. Sign with local keystore (v2+v3; override KEYSTORE/KEYSTORE_PASS for release builds)
if [ ! -f "$KEYSTORE" ]; then
  keytool -genkeypair -v \
    -keystore "$KEYSTORE" \
    -storepass "$KEYSTORE_PASS" \
    -keypass "$KEYSTORE_PASS" \
    -alias opd2409 \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=OPD2409 Ubuntu Switcher, OU=Mainline, O=OPD2409, C=CN" >/dev/null 2>&1
fi

"$BT/apksigner" sign \
  --ks "$KEYSTORE" \
  --ks-pass "pass:$KEYSTORE_PASS" \
  --key-pass "pass:$KEYSTORE_PASS" \
  --ks-key-alias opd2409 \
  --out "$OUT_APK" \
  "$BUILD_DIR/aligned.apk"

"$BT/apksigner" verify --verbose "$OUT_APK"
ls -lh "$OUT_APK"
shasum -a 256 "$OUT_APK"
