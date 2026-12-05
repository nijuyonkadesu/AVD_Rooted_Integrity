LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := avd_cloak_zygisk
LOCAL_SRC_FILES := main.cpp cloak_rules.cpp elf_got_hook.cpp
LOCAL_CPPFLAGS := -std=c++17 -O2 -fvisibility=hidden -Wall -Wextra -Werror
LOCAL_LDFLAGS := -Wl,--gc-sections
LOCAL_LDLIBS := -llog -ldl
include $(BUILD_SHARED_LIBRARY)
