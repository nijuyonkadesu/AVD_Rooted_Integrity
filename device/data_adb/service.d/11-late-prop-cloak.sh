#!/system/bin/sh
# Runs after sys.boot_completed=1 so SurfaceFlinger/RenderEngine/HALs have
# already resolved their shared libraries before we mask HAL-name props.
while [ "$(getprop sys.boot_completed)" != "1" ]; do sleep 2; done
sleep 5

RP=/data/adb/ksu/bin/resetprop
DEVICE=tokay
[ -f /data/adb/avd-fake/profile.env ] && . /data/adb/avd-fake/profile.env

$RP -n ro.hardware.power   "$DEVICE"
$RP -n ro.soc.model        "Tensor G4"
$RP -n ro.soc.manufacturer "Google"

# Intentionally do NOT spoof ro.hardware.egl ("mali") or ro.hardware.gralloc ("$DEVICE"):
# libEGL.so reads ro.hardware.egl lazily per app process to dlopen libEGL_<val>.so, so
# changing it causes eglGetDisplay to abort in GMS DroidGuard and app UIs. GL vendor/renderer
# are spoofed after EGL initialization by avd_cloak_zygisk and avd-cloak-xposed instead.
