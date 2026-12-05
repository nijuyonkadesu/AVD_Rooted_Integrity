package com.shichika.avdcloak;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.hardware.Sensor;
import android.media.MediaCodecInfo;
import android.os.Build;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Random;
import java.util.Set;

import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage;

public class MainHook implements IXposedHookLoadPackage {

    private static final String TAG = "AvdCloakXposed";
    private static final Random JITTER_RNG = new Random();

    private static final Set<String> NEVER_HOOK_PACKAGES = new HashSet<>(Arrays.asList(
            "android",
            "com.google.android.gms",
            "com.google.android.gsf",
            "com.android.vending",
            "com.rifsxd.ksunext",
            "me.weishu.kernelsu",
            "com.topjohnwu.magisk",
            "com.shichika.avdcloak"
    ));

    private static final String[] BLOCKED_FILE_PREFIXES = {
            "/dev/goldfish_",
            "/dev/qemu_",
            "/dev/hvc",
            "/dev/vport",
            "/dev/socket/qemud",
            "/dev/socket/baseband_ril",
            "/dev/block/vd",
            "/dev/block/platform/pci0000:00",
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
            "/system/lib64/libc_malloc_debug_qemu.so"
    };

    private static final Set<String> HIDDEN_PACKAGES = new HashSet<>(Arrays.asList(
            "com.android.emulator.multidisplay",
            "com.android.emulator.radio.config",
            "com.android.internal.ranchu.commonoverlay",
            "com.google.android.uwb.resources.goldfish.overlay",
            "com.google.android.connectivity.resources.goldfish.overlay",
            "com.google.android.networkstack.tethering.emulator"
    ));

    @Override
    public void handleLoadPackage(XC_LoadPackage.LoadPackageParam lpparam) {
        if (lpparam == null || lpparam.packageName == null) return;
        String pkg = lpparam.packageName;
        if (NEVER_HOOK_PACKAGES.contains(pkg)
                || pkg.startsWith("org.lsposed.")
                || pkg.startsWith("io.github.jingmatrix.")) {
            return;
        }

        hookSensors(lpparam.classLoader);
        hookFiles();
        hookPackageManager(lpparam.classLoader);
        hookGraphics(lpparam.classLoader);
        hookMediaCodecs();
        hookInputDevices(lpparam.classLoader);
        hookBuildAndIds();
        hookTelephony();
        hookMacAddress();
    }

    // -----------------------------------------------------------------------
    // 1. Sensors (Goldfish -> Pixel 9 tokay)
    // -----------------------------------------------------------------------
    private static String mapSensorName(String orig) {
        if (orig == null) return null;
        String low = orig.toLowerCase(Locale.US);
        if (!low.contains("goldfish") && !low.contains("ranchu")
                && !low.contains("qemu") && !low.contains("emulator")) {
            return null;
        }
        boolean uncal = low.contains("uncal");
        if (low.contains("accel")) {
            return uncal ? "ICM45631 Accelerometer-Uncalibrated" : "ICM45631 Accelerometer";
        }
        if (low.contains("gyro")) {
            return uncal ? "ICM45631 Gyroscope-Uncalibrated" : "ICM45631 Gyroscope";
        }
        if (low.contains("magnet")) {
            return uncal ? "MMC5616 Magnetometer-Uncalibrated" : "MMC5616 Magnetometer";
        }
        if (low.contains("pressure") || low.contains("baro")) {
            return "ICP20100 Pressure Sensor";
        }
        if (low.contains("light")) {
            return "TMD3733 Ambient Light";
        }
        if (low.contains("prox")) {
            return "TMD3733 Proximity (wake-up)";
        }
        if (low.contains("temp")) {
            return "ICM45631 Temperature";
        }
        if (low.contains("orient")) {
            return "Orientation Sensor";
        }
        return "Pixel Sensor";
    }

    private static String mapSensorVendor(String origName, String origVendor) {
        String nLow = origName == null ? "" : origName.toLowerCase(Locale.US);
        String vLow = origVendor == null ? "" : origVendor.toLowerCase(Locale.US);
        boolean emu = nLow.contains("goldfish") || nLow.contains("ranchu") || nLow.contains("qemu")
                || vLow.contains("goldfish") || vLow.contains("android open source")
                || vLow.contains("ranchu") || vLow.contains("qemu");
        if (!emu) return null;
        if (nLow.contains("accel") || nLow.contains("gyro") || nLow.contains("temp")) {
            return "Invensense";
        }
        if (nLow.contains("magnet")) return "MEMSIC";
        if (nLow.contains("pressure") || nLow.contains("baro")) return "InvenSense";
        if (nLow.contains("light") || nLow.contains("prox")) return "AMS";
        return "Google";
    }

    private static void sanitizeSensor(Sensor s) {
        if (s == null) return;
        try {
            String curName = (String) XposedHelpers.getObjectField(s, "mName");
            String curVendor = (String) XposedHelpers.getObjectField(s, "mVendor");
            String newName = mapSensorName(curName);
            String newVendor = mapSensorVendor(curName, curVendor);
            if (newName != null) XposedHelpers.setObjectField(s, "mName", newName);
            if (newVendor != null) XposedHelpers.setObjectField(s, "mVendor", newVendor);
        } catch (Throwable ignored) {
        }
    }

    private void hookSensors(ClassLoader cl) {
        try {
            XposedHelpers.findAndHookMethod(Sensor.class, "getName", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String mapped = mapSensorName((String) param.getResult());
                    if (mapped != null) param.setResult(mapped);
                }
            });
            XposedHelpers.findAndHookMethod(Sensor.class, "getVendor", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    Sensor s = (Sensor) param.thisObject;
                    String origName = null;
                    try {
                        origName = (String) XposedHelpers.getObjectField(s, "mName");
                    } catch (Throwable ignored) {
                    }
                    String mapped = mapSensorVendor(origName, (String) param.getResult());
                    if (mapped != null) param.setResult(mapped);
                }
            });
            Class<?> ssm = XposedHelpers.findClassIfExists("android.hardware.SystemSensorManager", cl);
            if (ssm != null) {
                XposedBridge.hookAllMethods(ssm, "getFullSensorList", new XC_MethodHook() {
                    @Override
                    @SuppressWarnings("unchecked")
                    protected void afterHookedMethod(MethodHookParam param) {
                        Object res = param.getResult();
                        if (res instanceof List<?>) {
                            for (Object item : (List<Object>) res) {
                                if (item instanceof Sensor) sanitizeSensor((Sensor) item);
                            }
                        }
                    }
                });
            }
            Class<?> seq = XposedHelpers.findClassIfExists(
                    "android.hardware.SystemSensorManager$SensorEventQueue", cl);
            if (seq != null) {
                XposedBridge.hookAllMethods(seq, "dispatchSensorEvent", new XC_MethodHook() {
                    @Override
                    protected void beforeHookedMethod(MethodHookParam param) {
                        if (param.args != null && param.args.length >= 2 && param.args[1] instanceof float[]) {
                            float[] vals = (float[]) param.args[1];
                            if (vals.length >= 3 && (vals[0] != 0f || vals[1] != 0f || vals[2] != 0f)) {
                                vals[0] += (JITTER_RNG.nextFloat() - 0.5f) * 0.002f;
                                vals[1] += (JITTER_RNG.nextFloat() - 0.5f) * 0.002f;
                                vals[2] += (JITTER_RNG.nextFloat() - 0.5f) * 0.002f;
                            }
                        }
                    }
                });
            }
        } catch (Throwable t) {
            XposedBridge.log(TAG + " sensor hook error: " + t.getMessage());
        }
    }

    // -----------------------------------------------------------------------
    // 2. Filesystem (/dev/goldfish_*, /dev/qemu_*, /sys/..., /dev/block/vd*)
    // -----------------------------------------------------------------------
    private static boolean isBlockedPath(String path) {
        if (path == null) return false;
        for (String pref : BLOCKED_FILE_PREFIXES) {
            if (path.startsWith(pref)) return true;
        }
        return false;
    }

    private static boolean isEmulatorEntryName(String name) {
        if (name == null) return false;
        String low = name.toLowerCase(Locale.US);
        return low.startsWith("goldfish")
                || low.startsWith("qemu")
                || low.startsWith("hvc")
                || low.startsWith("vport")
                || low.startsWith("gfsh")
                || (low.startsWith("vd") && low.length() <= 5);
    }

    private void hookFiles() {
        try {
            for (String m : new String[]{"exists", "canRead", "isFile", "isDirectory"}) {
                XposedHelpers.findAndHookMethod(File.class, m, new XC_MethodHook() {
                    @Override
                    protected void beforeHookedMethod(MethodHookParam param) {
                        File f = (File) param.thisObject;
                        if (f != null && isBlockedPath(f.getAbsolutePath())) {
                            param.setResult(Boolean.FALSE);
                        }
                    }
                });
            }
            XposedBridge.hookAllMethods(File.class, "list", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    Object res = param.getResult();
                    if (!(res instanceof String[])) return;
                    String[] arr = (String[]) res;
                    List<String> kept = new ArrayList<>(arr.length);
                    for (String s : arr) {
                        if (!isEmulatorEntryName(s)) kept.add(s);
                    }
                    if (kept.size() != arr.length) {
                        param.setResult(kept.toArray(new String[0]));
                    }
                }
            });
            XposedBridge.hookAllMethods(File.class, "listFiles", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    Object res = param.getResult();
                    if (!(res instanceof File[])) return;
                    File[] arr = (File[]) res;
                    List<File> kept = new ArrayList<>(arr.length);
                    for (File f : arr) {
                        if (f != null && !isBlockedPath(f.getAbsolutePath())
                                && !isEmulatorEntryName(f.getName())) {
                            kept.add(f);
                        }
                    }
                    if (kept.size() != arr.length) {
                        param.setResult(kept.toArray(new File[0]));
                    }
                }
            });
        } catch (Throwable t) {
            XposedBridge.log(TAG + " file hook error: " + t.getMessage());
        }
    }

    // -----------------------------------------------------------------------
    // 3. PackageManager (hide emulator/ranchu/goldfish overlay packages)
    // -----------------------------------------------------------------------
    private static boolean isHiddenPkg(String name) {
        if (name == null) return false;
        if (HIDDEN_PACKAGES.contains(name)) return true;
        return name.startsWith("com.android.emulator.")
                || name.startsWith("com.android.internal.ranchu.")
                || name.startsWith("com.android.systemui.emulation.")
                || name.startsWith("com.android.internal.emulation.")
                || name.contains(".goldfish.");
    }

    private void hookPackageManager(ClassLoader cl) {
        try {
            Class<?> apm = XposedHelpers.findClassIfExists("android.app.ApplicationPackageManager", cl);
            if (apm == null) return;

            XposedBridge.hookAllMethods(apm, "getInstalledPackages", new XC_MethodHook() {
                @Override
                @SuppressWarnings("unchecked")
                protected void afterHookedMethod(MethodHookParam param) {
                    Object res = param.getResult();
                    if (!(res instanceof List<?>)) return;
                    List<PackageInfo> list = (List<PackageInfo>) res;
                    list.removeIf(pi -> pi != null && isHiddenPkg(pi.packageName));
                }
            });
            XposedBridge.hookAllMethods(apm, "getInstalledApplications", new XC_MethodHook() {
                @Override
                @SuppressWarnings("unchecked")
                protected void afterHookedMethod(MethodHookParam param) {
                    Object res = param.getResult();
                    if (!(res instanceof List<?>)) return;
                    List<ApplicationInfo> list = (List<ApplicationInfo>) res;
                    list.removeIf(ai -> ai != null && isHiddenPkg(ai.packageName));
                }
            });
            for (String m : new String[]{"getPackageInfo", "getApplicationInfo"}) {
                XposedBridge.hookAllMethods(apm, m, new XC_MethodHook() {
                    @Override
                    protected void beforeHookedMethod(MethodHookParam param) {
                        if (param.args != null && param.args.length > 0 && param.args[0] instanceof String) {
                            String target = (String) param.args[0];
                            if (isHiddenPkg(target)) {
                                param.setThrowable(new PackageManager.NameNotFoundException(target));
                            }
                        }
                    }
                });
            }
        } catch (Throwable t) {
            XposedBridge.log(TAG + " pm hook error: " + t.getMessage());
        }
    }

    // -----------------------------------------------------------------------
    // 4. Graphics (ANGLE / SwiftShader -> ARM / Mali-G715)
    // -----------------------------------------------------------------------
    private void hookGraphics(ClassLoader cl) {
        XC_MethodHook glHook = new XC_MethodHook() {
            @Override
            protected void afterHookedMethod(MethodHookParam param) {
                if (param.args == null || param.args.length == 0 || !(param.args[0] instanceof Integer)) {
                    return;
                }
                int name = (Integer) param.args[0];
                String orig = (String) param.getResult();
                if (orig == null) return;
                String low = orig.toLowerCase(Locale.US);
                boolean isEmu = low.contains("google") || low.contains("angle")
                        || low.contains("swiftshader") || low.contains("goldfish")
                        || low.contains("emulator") || low.contains("subzero");
                if (!isEmu) return;
                if (name == 0x1F00) {
                    param.setResult("ARM");
                } else if (name == 0x1F01) {
                    param.setResult("Mali-G715");
                }
            }
        };
        for (String clsName : new String[]{
                "android.opengl.GLES10",
                "android.opengl.GLES20",
                "android.opengl.GLES30",
                "com.google.android.gles_jni.GLImpl"
        }) {
            try {
                Class<?> c = XposedHelpers.findClassIfExists(clsName, cl);
                if (c != null) XposedBridge.hookAllMethods(c, "glGetString", glHook);
            } catch (Throwable ignored) {
            }
        }
    }

    // -----------------------------------------------------------------------
    // 5. MediaCodecs (filter c2.goldfish.* / Goldfish* codec names)
    // -----------------------------------------------------------------------
    private void hookMediaCodecs() {
        try {
            XposedBridge.hookAllMethods(
                    Class.forName("android.media.MediaCodecList"),
                    "getCodecInfos",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            Object res = param.getResult();
                            if (!(res instanceof MediaCodecInfo[])) return;
                            MediaCodecInfo[] arr = (MediaCodecInfo[]) res;
                            List<MediaCodecInfo> kept = new ArrayList<>(arr.length);
                            for (MediaCodecInfo info : arr) {
                                if (info == null) continue;
                                String low = info.getName().toLowerCase(Locale.US);
                                if (!low.contains("goldfish") && !low.contains("ranchu")) {
                                    kept.add(info);
                                }
                            }
                            if (kept.size() != arr.length) {
                                param.setResult(kept.toArray(new MediaCodecInfo[0]));
                            }
                        }
                    });
        } catch (Throwable ignored) {
        }
    }

    // -----------------------------------------------------------------------
    // 6. InputDevice (qwerty2 / virtio_input -> fts_ts)
    // -----------------------------------------------------------------------
    private void hookInputDevices(ClassLoader cl) {
        try {
            XposedHelpers.findAndHookMethod("android.view.InputDevice", cl, "getName", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String orig = (String) param.getResult();
                    if (orig == null) return;
                    String low = orig.toLowerCase(Locale.US);
                    if (low.contains("qwerty") || low.contains("virtio")
                            || low.contains("goldfish") || low.contains("ranchu")) {
                        param.setResult("fts_ts");
                    }
                }
            });
        } catch (Throwable ignored) {
        }
    }

    // -----------------------------------------------------------------------
    // 7. Build.SERIAL / Build.getSerial()
    // -----------------------------------------------------------------------
    private void hookBuildAndIds() {
        try {
            if (Build.SERIAL != null && Build.SERIAL.startsWith("EMULATOR")) {
                XposedHelpers.setStaticObjectField(Build.class, "SERIAL", "39AD8C54833087EA");
            }
            XposedHelpers.findAndHookMethod(Build.class, "getSerial", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String res = (String) param.getResult();
                    if (res == null || res.isEmpty() || res.startsWith("EMULATOR")
                            || "unknown".equalsIgnoreCase(res)) {
                        param.setResult("39AD8C54833087EA");
                    }
                }
            });
        } catch (Throwable ignored) {
        }
    }

    // -----------------------------------------------------------------------
    // 8. Telephony defaults (+15555215554 / Android / 310260 / zeroed IDs)
    // -----------------------------------------------------------------------
    private void hookTelephony() {
        try {
            Class<?> tm = Class.forName("android.telephony.TelephonyManager");
            XposedBridge.hookAllMethods(tm, "getLine1Number", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String r = (String) param.getResult();
                    if (r != null && (r.contains("555521") || r.contains("5554"))) {
                        param.setResult("+16502530000");
                    }
                }
            });
            XposedBridge.hookAllMethods(tm, "getNetworkOperatorName", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String r = (String) param.getResult();
                    if ("Android".equalsIgnoreCase(r)) param.setResult("T-Mobile");
                }
            });
            XposedBridge.hookAllMethods(tm, "getSimOperatorName", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String r = (String) param.getResult();
                    if ("Android".equalsIgnoreCase(r)) param.setResult("T-Mobile");
                }
            });
            for (String m : new String[]{"getDeviceId", "getImei"}) {
                XposedBridge.hookAllMethods(tm, m, new XC_MethodHook() {
                    @Override
                    protected void afterHookedMethod(MethodHookParam param) {
                        String r = (String) param.getResult();
                        if ("000000000000000".equals(r)) {
                            param.setResult("358472190483217");
                        }
                    }
                });
            }
            XposedBridge.hookAllMethods(tm, "getSubscriberId", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String r = (String) param.getResult();
                    if ("310260000000000".equals(r)) {
                        param.setResult("310260482910473");
                    }
                }
            });
            XposedBridge.hookAllMethods(tm, "getSimSerialNumber", new XC_MethodHook() {
                @Override
                protected void afterHookedMethod(MethodHookParam param) {
                    String r = (String) param.getResult();
                    if ("89014103211118510720".equals(r)) {
                        param.setResult("89012604829104738192");
                    }
                }
            });
        } catch (Throwable ignored) {
        }
    }

    // -----------------------------------------------------------------------
    // 9. QEMU MAC OUI (52:54:00:...)
    // -----------------------------------------------------------------------
    private void hookMacAddress() {
        try {
            XposedBridge.hookAllMethods(
                    Class.forName("android.net.wifi.WifiInfo"),
                    "getMacAddress",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            String r = (String) param.getResult();
                            if (r != null && r.toLowerCase(Locale.US).startsWith("52:54:00")) {
                                param.setResult("02:8a:41:10:7c:29");
                            }
                        }
                    });
            XposedBridge.hookAllMethods(
                    Class.forName("java.net.NetworkInterface"),
                    "getHardwareAddress",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            Object res = param.getResult();
                            if (res instanceof byte[]) {
                                byte[] mac = (byte[]) res;
                                if (mac.length == 6 && mac[0] == 0x52 && mac[1] == 0x54 && mac[2] == 0x00) {
                                    param.setResult(new byte[]{0x02, (byte) 0x8a, 0x41, 0x10, 0x7c, 0x29});
                                }
                            }
                        }
                    });
            // Keep UTF_8 import referenced cleanly if unused elsewhere
            if (StandardCharsets.UTF_8 == null) throw new AssertionError();
        } catch (Throwable ignored) {
        }
    }
}
