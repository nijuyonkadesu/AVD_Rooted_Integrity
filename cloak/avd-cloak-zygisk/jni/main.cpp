#include <android/log.h>
#include <dlfcn.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cloak_rules.h"
#include "elf_got_hook.h"
#include "zygisk.hpp"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "AvdCloakZygisk", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "AvdCloakZygisk", __VA_ARGS__)

namespace {

// ---------------------------------------------------------------------------
// Companion (runs as root)
// ---------------------------------------------------------------------------
bool read_exact(int fd, void *buf, size_t len) {
    auto *p = static_cast<uint8_t *>(buf);
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

bool write_exact(int fd, const void *buf, size_t len) {
    const auto *p = static_cast<const uint8_t *>(buf);
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

std::vector<std::string> read_lines_trimmed(const char *path) {
    std::vector<std::string> out;
    FILE *f = fopen(path, "r");
    if (!f) return out;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) {
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
            s.pop_back();
        }
        size_t start = 0;
        while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
        s = s.substr(start);
        if (s.empty() || s[0] == '#') continue;
        out.push_back(std::move(s));
    }
    fclose(f);
    return out;
}

bool matches_prefix_or_exact(const std::string &pkg, const std::string &rule) {
    if (pkg == rule) return true;
    if (!rule.empty() && rule.back() == '*') {
        std::string pref = rule.substr(0, rule.size() - 1);
        return pkg.compare(0, pref.size(), pref) == 0;
    }
    return false;
}

bool should_cloak_process(int32_t uid, const std::string &nice_name) {
    if (uid < 10000) return false;

    std::string pkg = nice_name;
    size_t colon = pkg.find(':');
    if (colon != std::string::npos) pkg.resize(colon);
    if (pkg.empty()) return false;

    // Never touch Play Integrity / Play Store / Root / LSPosed / SystemUI components.
    static const char *const kAlwaysSkipPrefixes[] = {
        "com.google.android.gms",
        "com.google.android.gsf",
        "com.android.vending",
        "com.rifsxd.ksunext",
        "me.weishu.kernelsu",
        "com.topjohnwu.magisk",
        "org.lsposed.",
        "io.github.jingmatrix.",
        "com.shichika.avdcloak",
        "com.android.systemui",
        "com.android.settings",
        "com.android.phone",
        "com.android.providers.",
        "com.android.networkstack",
        "com.android.emulator.",
        "com.android.shell",
        "com.google.android.apps.nexuslauncher",
        "com.google.android.inputmethod.",
    };
    for (const char *skip : kAlwaysSkipPrefixes) {
        if (pkg.compare(0, strlen(skip), skip) == 0) return false;
    }

    auto custom_deny = read_lines_trimmed("/data/adb/avd-cloak/denylist.txt");
    for (const auto &rule : custom_deny) {
        if (matches_prefix_or_exact(pkg, rule)) return false;
    }

    auto targets = read_lines_trimmed("/data/adb/avd-cloak/targets.txt");
    if (!targets.empty()) {
        for (const auto &rule : targets) {
            if (matches_prefix_or_exact(pkg, rule)) return true;
        }
        return false;
    }
    return true;
}

void companion_handler(int fd) {
    int32_t uid = -1;
    uint32_t len = 0;
    if (!read_exact(fd, &uid, sizeof(uid)) || !read_exact(fd, &len, sizeof(len)) || len > 512) {
        uint8_t no = 0;
        write_exact(fd, &no, 1);
        return;
    }
    std::string name(len, '\0');
    if (len > 0 && !read_exact(fd, &name[0], len)) {
        uint8_t no = 0;
        write_exact(fd, &no, 1);
        return;
    }
    uint8_t allow = should_cloak_process(uid, name) ? 1 : 0;
    write_exact(fd, &allow, 1);
}

// ---------------------------------------------------------------------------
// JNI SystemProperties hook
// ---------------------------------------------------------------------------
jstring (*orig_sp_get)(JNIEnv *, jclass, jstring) = nullptr;
jstring (*orig_sp_get_def)(JNIEnv *, jclass, jstring, jstring) = nullptr;

std::string jstr_to_std(JNIEnv *env, jstring s) {
    if (!s) return {};
    const char *c = env->GetStringUTFChars(s, nullptr);
    std::string r = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return r;
}

jstring my_sp_get(JNIEnv *env, jclass cls, jstring key) {
    std::string k = jstr_to_std(env, key);
    if (const char *val = cloak::lookup_prop_override(k.c_str())) {
        return env->NewStringUTF(val);
    }
    return orig_sp_get ? orig_sp_get(env, cls, key) : env->NewStringUTF("");
}

jstring my_sp_get_def(JNIEnv *env, jclass cls, jstring key, jstring def) {
    std::string k = jstr_to_std(env, key);
    if (const char *val = cloak::lookup_prop_override(k.c_str())) {
        return val[0] ? env->NewStringUTF(val) : def;
    }
    return orig_sp_get_def ? orig_sp_get_def(env, cls, key, def) : def;
}

// ---------------------------------------------------------------------------
// Native PLT hooks
// ---------------------------------------------------------------------------
int (*orig_open)(const char *, int, ...) = nullptr;
int (*orig_open64)(const char *, int, ...) = nullptr;
int (*orig_openat)(int, const char *, int, ...) = nullptr;
int (*orig_openat64)(int, const char *, int, ...) = nullptr;
int (*orig___openat_2)(int, const char *, int) = nullptr;
int (*orig_access)(const char *, int) = nullptr;
int (*orig_faccessat)(int, const char *, int, int) = nullptr;
int (*orig_stat)(const char *, struct stat *) = nullptr;
int (*orig_lstat)(const char *, struct stat *) = nullptr;
int (*orig_fstatat)(int, const char *, struct stat *, int) = nullptr;
int (*orig_statx)(int, const char *, int, unsigned int, void *) = nullptr;
FILE *(*orig_fopen)(const char *, const char *) = nullptr;
DIR *(*orig_opendir)(const char *) = nullptr;
int (*orig___system_property_get)(const char *, char *) = nullptr;
const char *(*orig_ASensor_getName)(const void *) = nullptr;
const char *(*orig_ASensor_getVendor)(const void *) = nullptr;
const unsigned char *(*orig_glGetString)(unsigned int) = nullptr;
void *(*orig_dlopen)(const char *, int) = nullptr;
void *(*orig_android_dlopen_ext)(const char *, int, const void *) = nullptr;

template <typename Fn>
Fn resolve_fallback(Fn cur, const char *sym) {
    if (cur) return cur;
    return reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, sym));
}

int handle_open_path(const char *path) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -2;
    }
    int mfd = cloak::open_synthetic_fd(path);
    if (mfd >= 0) return mfd;
    return -1;
}

int my_open(const char *path, int flags, ...) {
    int res = handle_open_path(path);
    if (res == -2) return -1;
    if (res >= 0) return res;
    auto fn = resolve_fallback(orig_open, "open");
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
        return fn(path, flags, mode);
    }
    return fn(path, flags);
}

int my_open64(const char *path, int flags, ...) {
    int res = handle_open_path(path);
    if (res == -2) return -1;
    if (res >= 0) return res;
    auto fn = resolve_fallback(orig_open64, "open64");
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
        return fn(path, flags, mode);
    }
    return fn(path, flags);
}

int my_openat(int dirfd, const char *path, int flags, ...) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/')) {
        int res = handle_open_path(path);
        if (res == -2) return -1;
        if (res >= 0) return res;
    }
    auto fn = resolve_fallback(orig_openat, "openat");
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
        return fn(dirfd, path, flags, mode);
    }
    return fn(dirfd, path, flags);
}

int my_openat64(int dirfd, const char *path, int flags, ...) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/')) {
        int res = handle_open_path(path);
        if (res == -2) return -1;
        if (res >= 0) return res;
    }
    auto fn = resolve_fallback(orig_openat64, "openat64");
    if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
        return fn(dirfd, path, flags, mode);
    }
    return fn(dirfd, path, flags);
}

int my___openat_2(int dirfd, const char *path, int flags) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/')) {
        int res = handle_open_path(path);
        if (res == -2) return -1;
        if (res >= 0) return res;
    }
    return resolve_fallback(orig___openat_2, "__openat_2")(dirfd, path, flags);
}

int my_access(const char *path, int mode) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_access, "access")(path, mode);
}

int my_faccessat(int dirfd, const char *path, int mode, int flags) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/') && cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_faccessat, "faccessat")(dirfd, path, mode, flags);
}

int my_stat(const char *path, struct stat *st) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_stat, "stat")(path, st);
}

int my_lstat(const char *path, struct stat *st) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_lstat, "lstat")(path, st);
}

int my_fstatat(int dirfd, const char *path, struct stat *st, int flags) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/') && cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_fstatat, "fstatat")(dirfd, path, st, flags);
}

int my_statx(int dirfd, const char *path, int flags, unsigned int mask, void *buf) {
    if (path && (dirfd == AT_FDCWD || path[0] == '/') && cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return -1;
    }
    return resolve_fallback(orig_statx, "statx")(dirfd, path, flags, mask, buf);
}

FILE *my_fopen(const char *path, const char *mode) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return nullptr;
    }
    int mfd = cloak::open_synthetic_fd(path);
    if (mfd >= 0) {
        FILE *f = fdopen(mfd, mode ? mode : "r");
        if (!f) close(mfd);
        return f;
    }
    return resolve_fallback(orig_fopen, "fopen")(path, mode);
}

DIR *my_opendir(const char *path) {
    if (cloak::is_blocked_path(path)) {
        errno = ENOENT;
        return nullptr;
    }
    return resolve_fallback(orig_opendir, "opendir")(path);
}

int my___system_property_get(const char *name, char *value) {
    if (const char *val = cloak::lookup_prop_override(name)) {
        if (value) {
            size_t len = strnlen(val, 91);
            memcpy(value, val, len);
            value[len] = '\0';
            return static_cast<int>(len);
        }
        return static_cast<int>(strlen(val));
    }
    return resolve_fallback(orig___system_property_get, "__system_property_get")(name, value);
}

const char *my_ASensor_getName(const void *sensor) {
    auto fn = resolve_fallback(orig_ASensor_getName, "ASensor_getName");
    const char *orig = fn ? fn(sensor) : nullptr;
    if (const char *mapped = cloak::map_sensor_name(orig)) return mapped;
    return orig;
}

const char *my_ASensor_getVendor(const void *sensor) {
    auto vfn = resolve_fallback(orig_ASensor_getVendor, "ASensor_getVendor");
    auto nfn = resolve_fallback(orig_ASensor_getName, "ASensor_getName");
    const char *orig_v = vfn ? vfn(sensor) : nullptr;
    const char *orig_n = nfn ? nfn(sensor) : nullptr;
    if (const char *mapped = cloak::map_sensor_vendor(orig_n, orig_v)) return mapped;
    return orig_v;
}

const unsigned char *my_glGetString(unsigned int name) {
    auto fn = resolve_fallback(orig_glGetString, "glGetString");
    const unsigned char *orig = fn ? fn(name) : nullptr;
    if (const char *mapped = cloak::map_gl_string(name, reinterpret_cast<const char *>(orig))) {
        return reinterpret_cast<const unsigned char *>(mapped);
    }
    return orig;
}

std::mutex g_dlopen_mu;

const cloak::GotHookEntry kAppGotHooks[] = {
    {"open", reinterpret_cast<void *>(my_open), reinterpret_cast<void **>(&orig_open)},
    {"open64", reinterpret_cast<void *>(my_open64), reinterpret_cast<void **>(&orig_open64)},
    {"openat", reinterpret_cast<void *>(my_openat), reinterpret_cast<void **>(&orig_openat)},
    {"openat64", reinterpret_cast<void *>(my_openat64), reinterpret_cast<void **>(&orig_openat64)},
    {"__openat_2", reinterpret_cast<void *>(my___openat_2), reinterpret_cast<void **>(&orig___openat_2)},
    {"access", reinterpret_cast<void *>(my_access), reinterpret_cast<void **>(&orig_access)},
    {"faccessat", reinterpret_cast<void *>(my_faccessat), reinterpret_cast<void **>(&orig_faccessat)},
    {"stat", reinterpret_cast<void *>(my_stat), reinterpret_cast<void **>(&orig_stat)},
    {"lstat", reinterpret_cast<void *>(my_lstat), reinterpret_cast<void **>(&orig_lstat)},
    {"fstatat", reinterpret_cast<void *>(my_fstatat), reinterpret_cast<void **>(&orig_fstatat)},
    {"statx", reinterpret_cast<void *>(my_statx), reinterpret_cast<void **>(&orig_statx)},
    {"fopen", reinterpret_cast<void *>(my_fopen), reinterpret_cast<void **>(&orig_fopen)},
    {"opendir", reinterpret_cast<void *>(my_opendir), reinterpret_cast<void **>(&orig_opendir)},
    {"__system_property_get", reinterpret_cast<void *>(my___system_property_get),
     reinterpret_cast<void **>(&orig___system_property_get)},
    {"ASensor_getName", reinterpret_cast<void *>(my_ASensor_getName),
     reinterpret_cast<void **>(&orig_ASensor_getName)},
    {"ASensor_getVendor", reinterpret_cast<void *>(my_ASensor_getVendor),
     reinterpret_cast<void **>(&orig_ASensor_getVendor)},
    {"glGetString", reinterpret_cast<void *>(my_glGetString),
     reinterpret_cast<void **>(&orig_glGetString)},
};

void patch_app_solibs_after_dlopen() {
    std::lock_guard<std::mutex> lock(g_dlopen_mu);
    constexpr int kCount = static_cast<int>(sizeof(kAppGotHooks) / sizeof(kAppGotHooks[0]));
    cloak::patch_loaded_elfs_with_prefix("/data/app/", kAppGotHooks, kCount);
    cloak::patch_loaded_elfs_with_prefix("/data/user/", kAppGotHooks, kCount);
}

void *my_dlopen(const char *filename, int flags) {
    auto fn = resolve_fallback(orig_dlopen, "dlopen");
    void *h = fn(filename, flags);
    if (h) patch_app_solibs_after_dlopen();
    return h;
}

void *my_android_dlopen_ext(const char *filename, int flags, const void *extinfo) {
    auto fn = resolve_fallback(orig_android_dlopen_ext, "android_dlopen_ext");
    void *h = fn(filename, flags, extinfo);
    if (h) patch_app_solibs_after_dlopen();
    return h;
}

bool should_hook_mapped_elf(const char *path) {
    if (!path || path[0] != '/') return false;
    if (strncmp(path, "/data/app/", 10) == 0 || strncmp(path, "/data/user/", 11) == 0) {
        return true;
    }
    static const char *const kSuffixes[] = {
        "/libopenjdk.so",
        "/libjavacore.so",
        "/libandroid_runtime.so",
        "/libandroid.so",
        "/libGLESv2.so",
        "/libEGL.so",
        "/libmedia_jni.so",
        "/libnativeloader.so",
        "/libart.so",
    };
    size_t plen = strlen(path);
    for (const char *suf : kSuffixes) {
        size_t slen = strlen(suf);
        if (plen >= slen && strcmp(path + plen - slen, suf) == 0) return true;
    }
    return false;
}

struct PltRegCtx {
    zygisk::Api *api;
    dev_t dev;
    ino_t ino;
    const cloak::GotHookEntry *entries;
    int count;
};

void on_symbol_match(const char *sym, int index, void *user) {
    auto *ctx = static_cast<PltRegCtx *>(user);
    if (index < 0 || index >= ctx->count) return;
    const auto &e = ctx->entries[index];
    ctx->api->pltHookRegister(ctx->dev, ctx->ino, sym, e.replacement, e.original_out);
}

void install_plt_hooks(zygisk::Api *api) {
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return;

    static const cloak::GotHookEntry kAllPltHooks[] = {
        {"open", reinterpret_cast<void *>(my_open), reinterpret_cast<void **>(&orig_open)},
        {"open64", reinterpret_cast<void *>(my_open64), reinterpret_cast<void **>(&orig_open64)},
        {"openat", reinterpret_cast<void *>(my_openat), reinterpret_cast<void **>(&orig_openat)},
        {"openat64", reinterpret_cast<void *>(my_openat64), reinterpret_cast<void **>(&orig_openat64)},
        {"__openat_2", reinterpret_cast<void *>(my___openat_2), reinterpret_cast<void **>(&orig___openat_2)},
        {"access", reinterpret_cast<void *>(my_access), reinterpret_cast<void **>(&orig_access)},
        {"faccessat", reinterpret_cast<void *>(my_faccessat), reinterpret_cast<void **>(&orig_faccessat)},
        {"stat", reinterpret_cast<void *>(my_stat), reinterpret_cast<void **>(&orig_stat)},
        {"lstat", reinterpret_cast<void *>(my_lstat), reinterpret_cast<void **>(&orig_lstat)},
        {"fstatat", reinterpret_cast<void *>(my_fstatat), reinterpret_cast<void **>(&orig_fstatat)},
        {"statx", reinterpret_cast<void *>(my_statx), reinterpret_cast<void **>(&orig_statx)},
        {"fopen", reinterpret_cast<void *>(my_fopen), reinterpret_cast<void **>(&orig_fopen)},
        {"opendir", reinterpret_cast<void *>(my_opendir), reinterpret_cast<void **>(&orig_opendir)},
        {"__system_property_get", reinterpret_cast<void *>(my___system_property_get),
         reinterpret_cast<void **>(&orig___system_property_get)},
        {"ASensor_getName", reinterpret_cast<void *>(my_ASensor_getName),
         reinterpret_cast<void **>(&orig_ASensor_getName)},
        {"ASensor_getVendor", reinterpret_cast<void *>(my_ASensor_getVendor),
         reinterpret_cast<void **>(&orig_ASensor_getVendor)},
        {"glGetString", reinterpret_cast<void *>(my_glGetString),
         reinterpret_cast<void **>(&orig_glGetString)},
        {"dlopen", reinterpret_cast<void *>(my_dlopen),
         reinterpret_cast<void **>(&orig_dlopen)},
        {"android_dlopen_ext", reinterpret_cast<void *>(my_android_dlopen_ext),
         reinterpret_cast<void **>(&orig_android_dlopen_ext)},
    };
    constexpr int kAllCount = static_cast<int>(sizeof(kAllPltHooks) / sizeof(kAllPltHooks[0]));
    const char *sym_names[kAllCount];
    for (int i = 0; i < kAllCount; ++i) sym_names[i] = kAllPltHooks[i].symbol;

    std::set<std::pair<dev_t, ino_t>> seen;
    char line[1024];
    while (fgets(line, sizeof(line), maps)) {
        unsigned long start = 0, end = 0, off = 0, maj = 0, min = 0;
        unsigned long long ino = 0;
        char perms[8] = {};
        char path[512] = {};
        int n = sscanf(line, "%lx-%lx %7s %lx %lx:%lx %llu %511[^\n]",
                       &start, &end, perms, &off, &maj, &min, &ino, path);
        if (n < 8 || ino == 0) continue;
        // Trim leading whitespace before pathname
        const char *p = path;
        while (*p == ' ' || *p == '\t') ++p;
        if (!should_hook_mapped_elf(p)) continue;

        dev_t dev = makedev(static_cast<unsigned int>(maj), static_cast<unsigned int>(min));
        std::pair<dev_t, ino_t> key(dev, static_cast<ino_t>(ino));
        if (!seen.insert(key).second) continue;

        PltRegCtx ctx{api, dev, static_cast<ino_t>(ino), kAllPltHooks, kAllCount};
        cloak::visit_imported_symbols_for_path(p, sym_names, kAllCount, on_symbol_match, &ctx);
    }
    fclose(maps);

    if (!api->pltHookCommit()) {
        LOGW("pltHookCommit returned false");
    }
}

// ---------------------------------------------------------------------------
// Zygisk Module
// ---------------------------------------------------------------------------
class AvdCloakZygisk : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        this->api_ = api;
        this->env_ = env;
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        std::string name = jstr_to_std(env_, args->nice_name);
        int32_t uid = args->uid;

        int fd = api_->connectCompanion();
        if (fd < 0) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        uint32_t len = static_cast<uint32_t>(name.size());
        uint8_t allow = 0;
        bool ok = write_exact(fd, &uid, sizeof(uid)) &&
                  write_exact(fd, &len, sizeof(len)) &&
                  (len == 0 || write_exact(fd, name.data(), len)) &&
                  read_exact(fd, &allow, 1);
        close(fd);

        if (!ok || allow == 0) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        cloaked_ = true;
        process_name_ = std::move(name);

        JNINativeMethod sp_methods[] = {
            {"native_get", "(Ljava/lang/String;)Ljava/lang/String;",
             reinterpret_cast<void *>(my_sp_get)},
            {"native_get", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
             reinterpret_cast<void *>(my_sp_get_def)},
        };
        api_->hookJniNativeMethods(env_, "android/os/SystemProperties", sp_methods, 2);
        orig_sp_get = reinterpret_cast<decltype(orig_sp_get)>(sp_methods[0].fnPtr);
        orig_sp_get_def = reinterpret_cast<decltype(orig_sp_get_def)>(sp_methods[1].fnPtr);
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (!cloaked_) return;
        install_plt_hooks(api_);
        LOGI("Cloaked native PLT + JNI props for %s", process_name_.c_str());
    }

    void preServerSpecialize(zygisk::ServerSpecializeArgs *) override {
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

private:
    zygisk::Api *api_ = nullptr;
    JNIEnv *env_ = nullptr;
    bool cloaked_ = false;
    std::string process_name_;
};

}  // namespace

REGISTER_ZYGISK_MODULE(AvdCloakZygisk)
REGISTER_ZYGISK_COMPANION(companion_handler)
