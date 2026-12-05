#!/bin/bash
# Inject anti-emulator modifications directly into the kernel source files
# instead of using diff/patch hunks (which break every time AOSP cherry-picks
# something into the branch). Each section is idempotent: if our marker
# comment is already present, the edit is skipped.
#
# Modifications:
#   1. kernel/module/procfs.c -- filter goldfish/qemu/virtio entries from
#      /proc/modules
#   2. arch/arm64/kernel/cpuinfo.c -- print Tensor-G5-shaped CPU implementer
#      (0x41) and parts (Cortex-X4 / A720 / A520)
#   3. drivers/base/devtmpfs.c -- suppress devtmpfs nodes for
#      goldfish_* / qemu_* / ranchu_* names

set -euo pipefail

KERNEL_DIR="${1:?need path to kernel source tree}"
cd "${KERNEL_DIR}"

TARGET_ARCH="${TARGET_ARCH:-arm64}"
MARKER='AVD_SPOOF_INJECTED'

# ============================================================================
# 1. /proc/modules filter
# ============================================================================
f=kernel/module/procfs.c
if grep -q "${MARKER}" "$f"; then
    echo "  - ${f}: already injected"
else
    echo "  - ${f}: injecting /proc/modules blocklist"
    python3 - "$f" <<'PY'
import sys, re
path = sys.argv[1]
src = open(path).read()

block = r'''
/* AVD_SPOOF_INJECTED: hide emulator-fingerprint modules from /proc/modules */
static const char * const avd_hidden_module_names[] = {
	"goldfish_pipe", "goldfish_sync", "goldfish_address_space",
	"goldfish_battery", "goldfish_audio", "goldfish_camera",
	"goldfish_fb", "goldfish_tty", "goldfish_nand",
	"virt_wifi", "mac80211_hwsim",
	"virtio_gpu", "virtio_dma_buf", "virtio_snd", "virtio_input",
	"virtio_net", "virtio_blk", "virtio_pmem", "virtio_console",
	"virtio_balloon", "virtio_rng",
	NULL,
};
static bool avd_module_hidden(const char *name)
{
	int i;
	for (i = 0; avd_hidden_module_names[i]; i++)
		if (!strcmp(name, avd_hidden_module_names[i]))
			return true;
	return false;
}
'''

# Insert block right before the m_show function definition.
m = re.search(r'^static int m_show\(struct seq_file \*m, void \*p\)\s*\{', src, re.M)
assert m, "m_show not found in " + path
src = src[:m.start()] + block + '\n' + src[m.start():]

# Inside m_show, add an early return if the module name is hidden.
# Look for the first statement after the opening brace of m_show.
m2 = re.search(
    r'(static int m_show\(struct seq_file \*m, void \*p\)\s*\{\s*\n'
    r'\tstruct module \*mod[^;]*;\s*\n[^\n]*\n)',
    src
)
assert m2, "couldn't locate body of m_show"
inject = '\n\tif (avd_module_hidden(mod->name))\n\t\treturn 0;\n'
src = src[:m2.end()] + inject + src[m2.end():]

open(path, 'w').write(src)
PY
fi

# ============================================================================
# 2. /proc/cpuinfo spoof
# ============================================================================
if [[ "${TARGET_ARCH}" == "arm64" ]]; then
    f=arch/arm64/kernel/cpuinfo.c
    if grep -q "${MARKER}" "$f"; then
        echo "  - ${f}: already injected"
    else
        echo "  - ${f}: injecting Tensor-G5 MIDR spoof"
        python3 - "$f" <<'PY'
import sys, re
path = sys.argv[1]
src = open(path).read()

# Define the spoof helpers as a static block before c_show.
helper = r'''
/* AVD_SPOOF_INJECTED: Tensor G5 layout (cpu0 X4, cpu1-3 A720, cpu4-7 A520) */
struct avd_midr_entry { u8 variant; u8 implementer; u16 part; u8 revision; };
static const struct avd_midr_entry avd_midr_table[] = {
	{ 0x9, 0x41, 0xd4d, 0x1 },
	{ 0x9, 0x41, 0xd41, 0x1 },
	{ 0x9, 0x41, 0xd41, 0x1 },
	{ 0x9, 0x41, 0xd41, 0x1 },
	{ 0x9, 0x41, 0xd80, 0x1 },
	{ 0x9, 0x41, 0xd80, 0x1 },
	{ 0x9, 0x41, 0xd80, 0x1 },
	{ 0x9, 0x41, 0xd80, 0x1 },
};
static u32 avd_spoofed_midr(int cpu)
{
	const struct avd_midr_entry *e =
		&avd_midr_table[cpu < 0 || cpu >= (int)ARRAY_SIZE(avd_midr_table) ? 0 : cpu];
	return ((u32)e->implementer << 24)
	     | ((u32)(e->variant & 0xf) << 20)
	     | (0xfu << 16)
	     | ((u32)(e->part & 0xfff) << 4)
	     | (e->revision & 0xf);
}
'''

m = re.search(r'^static int c_show\(struct seq_file \*m, void \*v\)\s*\{', src, re.M)
assert m, "c_show not found"
src = src[:m.start()] + helper + '\n' + src[m.start():]

# Replace every MIDR_*(midr) with the spoofed equivalent. The variable `i` is
# the per-cpu index already in scope in c_show (for_each_online_cpu(i)).
src = re.sub(r'MIDR_IMPLEMENTOR\(midr\)', 'MIDR_IMPLEMENTOR(avd_spoofed_midr(i))', src)
src = re.sub(r'MIDR_VARIANT\(midr\)',      'MIDR_VARIANT(avd_spoofed_midr(i))',     src)
src = re.sub(r'MIDR_PARTNUM\(midr\)',      'MIDR_PARTNUM(avd_spoofed_midr(i))',     src)
src = re.sub(r'MIDR_REVISION\(midr\)',     'MIDR_REVISION(avd_spoofed_midr(i))',    src)
# midr and the cpuinfo pointer that fed it are both unused now; strip them
# (otherwise -Werror=unused-variable blocks the build).
src = re.sub(r'^\s*u32\s+midr\s*=\s*cpuinfo->reg_midr\s*;\s*\n', '\n', src, flags=re.M)
src = re.sub(r'^\s*struct\s+cpuinfo_arm64\s*\*\s*cpuinfo\s*=\s*[^;]+;\s*\n', '\n', src, flags=re.M)

open(path, 'w').write(src)
PY
    fi
elif [[ "${TARGET_ARCH}" == "x86_64" ]]; then
    f=arch/x86/kernel/cpu/proc.c
    if grep -q "${MARKER}" "$f"; then
        echo "  - ${f}: already injected"
    else
        echo "  - ${f}: injecting x86_64 /proc/cpuinfo anti-QEMU/hypervisor spoof"
        python3 - "$f" <<'PY'
import sys, re
path = sys.argv[1]
src = open(path).read()

helper = r'''
/* AVD_SPOOF_INJECTED: sanitize QEMU/KVM tells from x86 /proc/cpuinfo */
static const char *avd_x86_model_name(const char *raw)
{
	if (!raw || !raw[0])
		return "unknown";
	if (strstr(raw, "QEMU") || strstr(raw, "KVM") || strstr(raw, "Android"))
		return "Intel(R) Core(TM) i7-13700K";
	return raw;
}
'''

m = re.search(r'^static int show_cpuinfo\(struct seq_file \*m, void \*v\)\s*\{', src, re.M)
assert m, "show_cpuinfo not found in " + path
src = src[:m.start()] + helper + '\n' + src[m.start():]

old_model = 'c->x86_model_id[0] ? c->x86_model_id : "unknown"'
assert old_model in src, "x86_model_id expression not found in " + path
src = src.replace(old_model, 'avd_x86_model_name(c->x86_model_id)', 1)

old_flags = 'if (cpu_has(c, i) && x86_cap_flags[i] != NULL)'
assert old_flags in src, "x86_cap_flags check not found in " + path
src = src.replace(
    old_flags,
    'if (cpu_has(c, i) && x86_cap_flags[i] != NULL && strcmp(x86_cap_flags[i], "hypervisor") != 0)',
    1,
)

open(path, 'w').write(src)
PY
    fi

    # KernelSU-Next x86_64 build fixes (CONFIG_COMPAT=y from IA32_EMULATION and
    # __must_check strncpy_from_user on x86):
    ksud_h=drivers/kernelsu/runtime/ksud.h
    if [[ -f "${ksud_h}" ]] && ! grep -q "${MARKER}" "${ksud_h}"; then
        echo "  - ${ksud_h}: adding <linux/compat.h> for x86_64 CONFIG_COMPAT"
        python3 - "${ksud_h}" <<'PY'
import sys
path = sys.argv[1]
src = open(path).read()
anchor = '#include <asm/syscall.h>'
assert anchor in src, "anchor not found in " + path
src = src.replace(anchor, anchor + '\n#ifdef CONFIG_COMPAT\n#include <linux/compat.h> /* AVD_SPOOF_INJECTED */\n#endif', 1)
open(path, 'w').write(src)
PY
    fi

    sucompat_c=drivers/kernelsu/feature/sucompat.c
    if [[ -f "${sucompat_c}" ]] && ! grep -q "${MARKER}" "${sucompat_c}"; then
        echo "  - ${sucompat_c}: checking strncpy_from_user return value on x86_64"
        python3 - "${sucompat_c}" <<'PY'
import sys
path = sys.argv[1]
src = open(path).read()
old = '\tstrncpy_from_user(path, *filename_user, sizeof(path));'
assert old in src, "strncpy_from_user line not found in " + path
new = '\tif (strncpy_from_user(path, *filename_user, sizeof(path)) < 0) /* AVD_SPOOF_INJECTED */\n\t\treturn 0;'
src = src.replace(old, new, 1)
open(path, 'w').write(src)
PY
    fi

    app_profile_c=drivers/kernelsu/policy/app_profile.c
    if [[ -f "${app_profile_c}" ]] && ! grep -q "${MARKER}" "${app_profile_c}"; then
        echo "  - ${app_profile_c}: using test_syscall_work(SECCOMP) for CONFIG_GENERIC_ENTRY on x86_64"
        python3 - "${app_profile_c}" <<'PY'
import sys
path = sys.argv[1]
src = open(path).read()
old = '\tif (likely(test_thread_flag(TIF_SECCOMP)))'
assert old in src, "test_thread_flag(TIF_SECCOMP) not found in " + path
new = (
    '#if defined(CONFIG_GENERIC_ENTRY) && LINUX_VERSION_CODE >= KERNEL_VERSION(5, 11, 0) /* AVD_SPOOF_INJECTED */\n'
    '\tif (likely(test_syscall_work(SECCOMP)))\n'
    '#else\n'
    '\tif (likely(test_thread_flag(TIF_SECCOMP)))\n'
    '#endif'
)
src = src.replace(old, new, 1)
open(path, 'w').write(src)
PY
    fi

    selinux_hide_c=drivers/kernelsu/feature/selinux_hide.c
    if [[ -f "${selinux_hide_c}" ]] && ! grep -q "${MARKER}" "${selinux_hide_c}"; then
        echo "  - ${selinux_hide_c}: adding <linux/kallsyms.h> on x86_64"
        python3 - "${selinux_hide_c}" <<'PY'
import sys
path = sys.argv[1]
src = open(path).read()
anchor = '#include <linux/version.h>'
assert anchor in src, "anchor not found in " + path
src = src.replace(anchor, anchor + '\n#include <linux/kallsyms.h> /* AVD_SPOOF_INJECTED */', 1)
open(path, 'w').write(src)
PY
    fi
else
    echo "ERROR: unsupported TARGET_ARCH='${TARGET_ARCH}' (expected arm64 or x86_64)" >&2
    exit 1
fi

# ============================================================================
# 3. devtmpfs node suppression -- DISABLED
# ============================================================================
# Kernel-level suppression of goldfish_*/qemu_*/ranchu_* /dev nodes breaks
# the AVD bringup: /dev/goldfish_pipe and /dev/goldfish_sync are the only
# host-guest channels init relies on. Hiding them here gives a stuck-at-init
# boot. The right tool is SUSFS sus_path applied at runtime against the same
# names, which our 02-avd-deeper-spoof.sh on-device script already handles.
echo "  - drivers/base/devtmpfs.c: SKIPPED (would break AVD init)"

echo "==> kernel customization complete"
