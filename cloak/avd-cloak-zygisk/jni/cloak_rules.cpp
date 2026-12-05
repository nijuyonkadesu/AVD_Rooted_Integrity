#include "cloak_rules.h"

#include <fcntl.h>
#include <linux/memfd.h>
#include <string.h>
#include <strings.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace cloak {

namespace {

bool starts_with(const char *s, const char *prefix) {
    return s != nullptr && strncmp(s, prefix, strlen(prefix)) == 0;
}

bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return false;
    return strcasestr(hay, needle) != nullptr;
}

int make_memfd(const char *data, size_t len) {
    int fd = static_cast<int>(syscall(__NR_memfd_create, "jit-cache", MFD_CLOEXEC));
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        off += static_cast<size_t>(n);
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

}  // namespace

bool is_blocked_path(const char *path) {
    if (!path || path[0] != '/') return false;

    static const char *const kPrefixes[] = {
        "/dev/goldfish_",
        "/dev/qemu_",
        "/dev/hvc",
        "/dev/vport",
        "/dev/socket/qemud",
        "/dev/socket/baseband_ril",
        "/dev/block/vd",
        "/sys/block/vd",
        "/sys/class/block/vd",
        "/sys/qemu_trace",
        "/sys/devices/virtual/misc/goldfish_",
        "/sys/devices/platform/GFSH",
        "/sys/devices/platform/QEMU",
        "/sys/bus/acpi/devices/GFSH",
        "/sys/class/power_supply/goldfish_battery",
        "/sys/devices/virtual/dmi/id/",
        "/system/lib/libc_malloc_debug_qemu.so",
        "/system/lib64/libc_malloc_debug_qemu.so",
    };
    for (const char *p : kPrefixes) {
        if (starts_with(path, p)) return true;
    }
    if (strcmp(path, "/dev/block/platform/pci0000:00") == 0 ||
        starts_with(path, "/dev/block/platform/pci0000:00/")) {
        return true;
    }
    return false;
}

int open_synthetic_fd(const char *path) {
    if (!path) return -1;

    if (strcmp(path, "/proc/tty/drivers") == 0) {
        static const char kTtyDrivers[] =
            "/dev/tty             /dev/tty        5       0 system:/dev/tty\n"
            "/dev/console         /dev/console    5       1 system:console\n"
            "/dev/ptmx            /dev/ptmx       5       2 system\n"
            "ttyMSM               /dev/ttyMSM   242       0 serial\n";
        return make_memfd(kTtyDrivers, sizeof(kTtyDrivers) - 1);
    }

    if (strcmp(path, "/proc/bus/input/devices") == 0) {
        static const char kInputDevs[] =
            "I: Bus=0018 Vendor=0000 Product=0000 Version=0000\n"
            "N: Name=\"fts_ts\"\n"
            "P: Phys=fts_ts/input0\n"
            "H: Handlers=event0\n"
            "\n"
            "I: Bus=0019 Vendor=0001 Product=0001 Version=0100\n"
            "N: Name=\"gpio-keys\"\n"
            "P: Phys=gpio-keys/input0\n"
            "H: Handlers=event1\n";
        return make_memfd(kInputDevs, sizeof(kInputDevs) - 1);
    }

    if (strcmp(path, "/sys/class/net/eth0/address") == 0 ||
        strcmp(path, "/sys/class/net/wlan0/address") == 0) {
        static const char kMac[] = "02:8a:41:10:7c:29\n";
        return make_memfd(kMac, sizeof(kMac) - 1);
    }

    return -1;
}

const char *lookup_prop_override(const char *key) {
    if (!key) return nullptr;

    struct Kv {
        const char *k;
        const char *v;
    };
    static const Kv kOverrides[] = {
        {"ro.serialno", "39AD8C54833087EA"},
        {"ro.boot.serialno", "39AD8C54833087EA"},
        {"ro.boot.boot_devices", "14700000.ufs"},
        {"ro.hardware", "tokay"},
        {"ro.boot.hardware", "tokay"},
        {"ro.hardware.power", "tokay"},
        // Intentionally omit ro.hardware.gralloc and ro.hardware.egl: libEGL/gralloc use
        // them to dlopen libEGL_emulation.so / gralloc.ranchu.so; spoofing them crashes eglGetDisplay.
        {"ro.hardware.vulkan", "tokay"},
        {"ro.boot.hardware.vulkan", "tokay"},
        {"ro.hardware.audio.primary", "cs35l45"},
        {"ro.product.board", "tokay"},
        {"ro.soc.manufacturer", "Google"},
        {"ro.soc.model", "Tensor G4"},
        {"ro.build.flavor", "tokay_beta-user"},
        {"ro.kernel.qemu", "0"},
        {"ro.boot.qemu", ""},
        {"ro.vendor.uwb.dev", ""},
    };
    for (const auto &kv : kOverrides) {
        if (strcmp(key, kv.k) == 0) return kv.v;
    }
    if (starts_with(key, "ro.boot.qemu.") && strcmp(key, "ro.boot.qemu.adb.pubkey") != 0) {
        return "";
    }
    if (starts_with(key, "qemu.")) {
        return "";
    }
    return nullptr;
}

const char *map_sensor_name(const char *orig_name) {
    if (!orig_name) return nullptr;
    if (!contains_ci(orig_name, "goldfish") && !contains_ci(orig_name, "ranchu") &&
        !contains_ci(orig_name, "qemu") && !contains_ci(orig_name, "emulator")) {
        return nullptr;
    }
    if (contains_ci(orig_name, "accel")) {
        return contains_ci(orig_name, "uncal") ? "ICM45631 Accelerometer-Uncalibrated"
                                               : "ICM45631 Accelerometer";
    }
    if (contains_ci(orig_name, "gyro")) {
        return contains_ci(orig_name, "uncal") ? "ICM45631 Gyroscope-Uncalibrated"
                                               : "ICM45631 Gyroscope";
    }
    if (contains_ci(orig_name, "magnet")) {
        return contains_ci(orig_name, "uncal") ? "MMC5616 Magnetometer-Uncalibrated"
                                               : "MMC5616 Magnetometer";
    }
    if (contains_ci(orig_name, "pressure") || contains_ci(orig_name, "baro")) {
        return "ICP20100 Pressure Sensor";
    }
    if (contains_ci(orig_name, "light")) {
        return "TMD3733 Ambient Light";
    }
    if (contains_ci(orig_name, "prox")) {
        return "TMD3733 Proximity (wake-up)";
    }
    if (contains_ci(orig_name, "temp")) {
        return "ICM45631 Temperature";
    }
    if (contains_ci(orig_name, "orient")) {
        return "Orientation Sensor";
    }
    return "Pixel Sensor";
}

const char *map_sensor_vendor(const char *orig_name, const char *orig_vendor) {
    bool emu_name = orig_name && (contains_ci(orig_name, "goldfish") ||
                                  contains_ci(orig_name, "ranchu") ||
                                  contains_ci(orig_name, "qemu"));
    bool emu_vendor = orig_vendor && (contains_ci(orig_vendor, "goldfish") ||
                                      contains_ci(orig_vendor, "android open source") ||
                                      contains_ci(orig_vendor, "ranchu") ||
                                      contains_ci(orig_vendor, "qemu"));
    if (!emu_name && !emu_vendor) return nullptr;

    if (orig_name) {
        if (contains_ci(orig_name, "accel") || contains_ci(orig_name, "gyro") ||
            contains_ci(orig_name, "temp")) {
            return "Invensense";
        }
        if (contains_ci(orig_name, "magnet")) return "MEMSIC";
        if (contains_ci(orig_name, "pressure") || contains_ci(orig_name, "baro")) {
            return "InvenSense";
        }
        if (contains_ci(orig_name, "light") || contains_ci(orig_name, "prox")) {
            return "AMS";
        }
    }
    return "Google";
}

const char *map_gl_string(unsigned int name, const char *orig) {
    if (!orig) return nullptr;
    constexpr unsigned int kGlVendor = 0x1F00;
    constexpr unsigned int kGlRenderer = 0x1F01;
    if (name == kGlVendor) {
        if (contains_ci(orig, "google") || contains_ci(orig, "angle") ||
            contains_ci(orig, "swiftshader") || contains_ci(orig, "goldfish") ||
            contains_ci(orig, "emulator")) {
            return "ARM";
        }
    } else if (name == kGlRenderer) {
        if (contains_ci(orig, "google") || contains_ci(orig, "angle") ||
            contains_ci(orig, "swiftshader") || contains_ci(orig, "goldfish") ||
            contains_ci(orig, "emulator") || contains_ci(orig, "subzero")) {
            return "Mali-G715";
        }
    }
    return nullptr;
}

}  // namespace cloak
