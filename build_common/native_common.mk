BUILD_VARIANT := release

ifeq ($(NDK_DEBUG), 1)
    BUILD_VARIANT := debug
endif

AE_BRIDGE_INCLUDES := $(JNI_LOCAL_PATH)/ae-bridge/
M64P_API_INCLUDES := $(JNI_LOCAL_PATH)/../mupen64plus-core/upstream/src/api/

COMMON_FLAGS := -Oz -fcommon -ffast-math -ftree-vectorize -fno-omit-frame-pointer

ifeq ($(TARGET_ARCH_ABI), armeabi-v7a)
COMMON_FLAGS +=                     \
    -march=armv7-a                  \
    -mfloat-abi=softfp              \
    -mfpu=neon
endif

ifneq ($(BUILD_VARIANT), debug)
ifneq ($(HOST_OS),windows)
    COMMON_FLAGS += -flto
    COMMON_LDFLAGS += $(COMMON_FLAGS)
endif
endif

COMMON_CFLAGS := $(COMMON_FLAGS)    \
    -fvisibility=hidden -Wno-error=implicit-function-declaration

COMMON_CPPFLAGS := $(COMMON_FLAGS)    \
    -fvisibility-inlines-hidden

