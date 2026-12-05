# shellcheck disable=SC2034
SKIPUNZIP=0

ui_print "- Installing AVD Cloak (Zygisk Native)"
mkdir -p /data/adb/avd-cloak
chmod 0755 /data/adb/avd-cloak
if [ ! -f /data/adb/avd-cloak/denylist.txt ]; then
  cat <<'EOF' > /data/adb/avd-cloak/denylist.txt
# Optional extra packages to skip (exact name or prefix*).
# Play Services, Play Store, GSF, KernelSU, Vector, and SystemUI are always skipped.
EOF
  chmod 0644 /data/adb/avd-cloak/denylist.txt
fi

if [ ! -f /data/adb/avd-cloak/targets.txt ]; then
  cat <<'EOF' > /data/adb/avd-cloak/targets.txt
# Optional allowlist. When empty (default), all user apps (uid >= 10000) except
# GMS / Play Store / root / system packages are cloaked automatically.
EOF
  chmod 0644 /data/adb/avd-cloak/targets.txt
fi

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm_recursive "$MODPATH/zygisk" 0 0 0755 0755
