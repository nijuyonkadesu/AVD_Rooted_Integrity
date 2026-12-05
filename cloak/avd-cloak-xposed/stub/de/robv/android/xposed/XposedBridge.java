package de.robv.android.xposed;

import java.lang.reflect.Member;
import java.util.Collections;
import java.util.Set;

public class XposedBridge {
    public static void log(String text) {}
    public static void log(Throwable t) {}
    public static Set<?> hookAllMethods(Class<?> hookClass, String methodName, XC_MethodHook callback) {
        return Collections.emptySet();
    }
    public static Object hookMethod(Member hookMethod, XC_MethodHook callback) {
        return null;
    }
}
