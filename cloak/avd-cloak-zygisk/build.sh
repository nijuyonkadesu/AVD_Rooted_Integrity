#!/usr/bin/env bash
set -euo pipefail

DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
if [[ ! -d "$SDK/ndk" && -d /workspace/ndk ]]; then
    SDK=/workspace
fi

NDK_BUILD=$(find "$SDK/ndk" -maxdepth 2 -name ndk-build -type f | sort -V | tail -n 1 || true)
[[ -x "$NDK_BUILD" ]] || { echo "ERROR: ndk-build not found under $SDK/ndk" >&2; exit 1; }

OUT_DIR="${OUT_DIR:-$DIR/out}"
BUILD_TMP="$DIR/.build"
rm -rf "$BUILD_TMP"
mkdir -p "$BUILD_TMP/pkg/zygisk" "$OUT_DIR"

echo "==> Compiling avd_cloak_zygisk (arm64-v8a + x86_64)..."
"$NDK_BUILD" -C "$DIR/jni" \
    NDK_OUT="$BUILD_TMP/obj" \
    NDK_LIBS_OUT="$BUILD_TMP/libs" \
    -j "$(nproc)"

cp -a "$DIR/template/." "$BUILD_TMP/pkg/"
cp -f "$BUILD_TMP/libs/arm64-v8a/libavd_cloak_zygisk.so" "$BUILD_TMP/pkg/zygisk/arm64-v8a.so"
cp -f "$BUILD_TMP/libs/x86_64/libavd_cloak_zygisk.so"    "$BUILD_TMP/pkg/zygisk/x86_64.so"

OUT_ZIP="$OUT_DIR/avd_cloak_zygisk.zip"
python3 - "$BUILD_TMP/pkg" "$OUT_ZIP" <<'PY'
import sys, pathlib, zipfile

root, out_zip = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
with zipfile.ZipFile(out_zip, 'w', compression=zipfile.ZIP_DEFLATED) as z:
    for p in sorted(root.rglob('*')):
        if p.is_file():
            rel = p.relative_to(root).as_posix()
            zi = zipfile.ZipInfo(rel)
            mode = 0o755 if (rel.endswith('.so') or rel.endswith('update-binary') or rel.endswith('.sh')) else 0o644
            zi.external_attr = (0o100000 | mode) << 16
            z.writestr(zi, p.read_bytes())
PY

echo "==> Built $OUT_ZIP ($(stat -c%s "$OUT_ZIP") bytes)"
