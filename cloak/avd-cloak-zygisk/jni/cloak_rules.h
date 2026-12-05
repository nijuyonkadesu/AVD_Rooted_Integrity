#pragma once

#include <stddef.h>

namespace cloak {

// Returns true if the filesystem path should be hidden (ENOENT) from cloaked apps.
bool is_blocked_path(const char *path);

// If path should return synthetic content (e.g. /proc/tty/drivers, MAC address),
// returns a newly created memfd (>= 0) positioned at offset 0. Otherwise -1.
int open_synthetic_fd(const char *path);

// Returns a spoofed property value if key should be overridden, or nullptr.
const char *lookup_prop_override(const char *key);

// Maps emulator/goldfish sensor names/vendors to Pixel 9 (tokay) strings.
// Returns nullptr when input has no emulator tells.
const char *map_sensor_name(const char *orig_name);
const char *map_sensor_vendor(const char *orig_name, const char *orig_vendor);

// Maps GL_VENDOR (0x1F00) / GL_RENDERER (0x1F01) to ARM / Mali-G715 when
// emulator/ANGLE/SwiftShader strings appear. Returns nullptr otherwise.
const char *map_gl_string(unsigned int name, const char *orig);

}  // namespace cloak
