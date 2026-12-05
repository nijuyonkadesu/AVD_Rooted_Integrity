#!/usr/bin/env bash
# Headless Linux KVM launcher for AVD_Rooted_Integrity (x86_64 bzImage).
# Leaves the macOS/arm64 scripts/start_avd.sh untouched.
#
# Override defaults via env vars:
#   AVD=integrity_phone_api36 ./scripts/start_avd_linux.sh
#   KERNEL=/abs/path/bzImage ./scripts/start_avd_linux.sh
#   ANDROID_SDK_ROOT=$HOME/Android/Sdk ./scripts/start_avd_linux.sh

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
AVD_NAME="${AVD:-integrity_phone_api36}"
KERNEL="${KERNEL:-$REPO_ROOT/kernel-build/out/bzImage}"
SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
EMU="${EMULATOR:-$SDK_ROOT/emulator/emulator}"
LOG="${LOG:-$REPO_ROOT/avd-boot.log}"

[[ -x "$EMU" ]] || { echo "ERROR: emulator binary not found at $EMU" >&2; exit 1; }
[[ -f "$KERNEL" ]] || { echo "ERROR: kernel image not found at $KERNEL" >&2; exit 1; }
[[ -d "$HOME/.android/avd/${AVD_NAME}.avd" ]] || {
    echo "ERROR: AVD '$AVD_NAME' not found in $HOME/.android/avd/" >&2
    exit 1
}

if [[ " $(id -nG) " != *" kvm "* ]]; then
    printf -v launch_cmd '%q ' bash "$0" "$@"
    exec sg kvm -c "$launch_cmd"
fi

ulimit -n 4096

if command -v systemctl >/dev/null 2>&1; then
    systemctl --user start android-emulator-network.service 2>/dev/null || true
fi

AVD_CFG="$HOME/.android/avd/${AVD_NAME}.avd/config.ini"
if [[ -f "$AVD_CFG" ]] && ! grep -q "^hw\.wifi\.enabled" "$AVD_CFG"; then
    echo "hw.wifi.enabled = yes" >> "$AVD_CFG"
fi

export ANDROID_SDK_ROOT="$SDK_ROOT"
export ANDROID_HOME="$SDK_ROOT"
export ANDROID_EMU_FORCE_QUICKBOOT_FILE_BACKED="${ANDROID_EMU_FORCE_QUICKBOOT_FILE_BACKED:-0}"

exec "$EMU" \
    -avd "$AVD_NAME" \
    -kernel "$KERNEL" \
    -no-window -no-audio \
    -gpu swangle -feature -Vulkan \
    -accel on -memory "${EMULATOR_MEMORY:-8192}" -cores "${EMULATOR_CORES:-4}" -port "${EMULATOR_PORT:-5554}" \
    -no-snapshot "$@" 2>&1 | tee "$LOG"
