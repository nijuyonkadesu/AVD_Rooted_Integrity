#!/usr/bin/env bash
set -euo pipefail

DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
if [[ ! -d "$SDK/platforms/android-36" && -d /workspace/platforms/android-36 ]]; then
    SDK=/workspace
fi

BUILD_TOOLS=$(ls -d "$SDK"/build-tools/3* 2>/dev/null | sort -V | tail -n 1 || true)
[[ -d "$BUILD_TOOLS" ]] || { echo "ERROR: Android build-tools not found under $SDK/build-tools" >&2; exit 1; }
ANDROID_JAR=$(ls "$SDK"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -n 1 || true)
[[ -f "$ANDROID_JAR" ]] || { echo "ERROR: android.jar not found under $SDK/platforms" >&2; exit 1; }

if ! command -v javac >/dev/null 2>&1; then
    for cand in \
        "${JAVA_HOME:-}/bin/javac" \
        /usr/lib/jvm/java-17-openjdk-*/bin/javac \
        /usr/lib/jvm/java-21-openjdk-*/bin/javac \
        /usr/lib/jvm/default-java/bin/javac \
        "$HOME/android-studio/jbr/bin/javac" \
        /opt/android-studio/jbr/bin/javac \
        /usr/local/android-studio/jbr/bin/javac; do
        if [[ -x "$cand" ]]; then
            export JAVA_HOME="$(cd -- "$(dirname -- "$cand")/.." && pwd)"
            export PATH="$JAVA_HOME/bin:$PATH"
            break
        fi
    done
fi

command -v javac >/dev/null || {
    echo "ERROR: javac not found (need JDK 17+ — e.g. 'sudo apt install -y openjdk-17-jdk' or set JAVA_HOME)" >&2
    exit 1
}
command -v keytool >/dev/null || { echo "ERROR: keytool not found" >&2; exit 1; }

OUT_DIR="${OUT_DIR:-$DIR/out}"
BUILD_TMP="$DIR/.build"
rm -rf "$BUILD_TMP"
mkdir -p "$BUILD_TMP/stub_classes" "$BUILD_TMP/app_classes" "$BUILD_TMP/dex" "$OUT_DIR"

echo "==> Compiling compile-only Xposed stubs..."
find "$DIR/stub" -name '*.java' > "$BUILD_TMP/stub_srcs.txt"
javac --release 11 -cp "$ANDROID_JAR" -d "$BUILD_TMP/stub_classes" @"$BUILD_TMP/stub_srcs.txt"

echo "==> Compiling avd-cloak-xposed module..."
find "$DIR/src" -name '*.java' > "$BUILD_TMP/app_srcs.txt"
javac --release 11 -cp "$ANDROID_JAR:$BUILD_TMP/stub_classes" -d "$BUILD_TMP/app_classes" @"$BUILD_TMP/app_srcs.txt"

echo "==> Converting classes to DEX..."
"$BUILD_TOOLS/d8" --min-api 29 --lib "$ANDROID_JAR" \
    --output "$BUILD_TMP/dex" \
    $(find "$BUILD_TMP/app_classes" -name '*.class')

echo "==> Packaging APK with aapt2..."
"$BUILD_TOOLS/aapt2" link \
    -I "$ANDROID_JAR" \
    --manifest "$DIR/AndroidManifest.xml" \
    -A "$DIR/assets" \
    --min-sdk-version 29 \
    --target-sdk-version 36 \
    -o "$BUILD_TMP/unaligned.apk"

(
    cd "$BUILD_TMP/dex"
    python3 - "$BUILD_TMP/unaligned.apk" classes.dex <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'a', compression=zipfile.ZIP_DEFLATED) as z:
    z.write(sys.argv[2], 'classes.dex')
PY
)

"$BUILD_TOOLS/zipalign" -f 4 "$BUILD_TMP/unaligned.apk" "$BUILD_TMP/aligned.apk"

KEYSTORE="${KEYSTORE:-$DIR/.debug.keystore}"
if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v -keystore "$KEYSTORE" -storepass android -keypass android \
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi

OUT_APK="$OUT_DIR/avd-cloak-xposed.apk"
"$BUILD_TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT_APK" "$BUILD_TMP/aligned.apk"

echo "==> Built $OUT_APK ($(stat -c%s "$OUT_APK") bytes)"
