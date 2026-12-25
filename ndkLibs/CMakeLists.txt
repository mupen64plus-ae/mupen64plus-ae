cmake_minimum_required(VERSION 3.22)

project(ndk-libs LANGUAGES C CXX ASM)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Common optimization / ABI flags matching build_common/native_common.mk
# Note: -flto is intentionally omitted from static archives so they link cleanly
# across both CMake and ndk-build consumers regardless of LTO settings.
set(NDKLIBS_COMMON_FLAGS
    -Oz
    -ffast-math
    -ftree-vectorize
    -fno-omit-frame-pointer
)

if(ANDROID_ABI STREQUAL "armeabi-v7a")
    list(APPEND NDKLIBS_COMMON_FLAGS -march=armv7-a -mfloat-abi=softfp -mfpu=neon)
endif()

# ==============================================================================
# 1. libpng (static)
# ==============================================================================
set(PNG_SOURCES
    png/png.c
    png/pngerror.c
    png/pngget.c
    png/pngmem.c
    png/pngpread.c
    png/pngread.c
    png/pngrio.c
    png/pngrtran.c
    png/pngrutil.c
    png/pngset.c
    png/pngtrans.c
    png/pngwio.c
    png/pngwrite.c
    png/pngwtran.c
    png/pngwutil.c
)

if(ANDROID_ABI STREQUAL "armeabi-v7a" OR ANDROID_ABI STREQUAL "arm64-v8a")
    list(APPEND PNG_SOURCES
        png/arm/arm_init.c
        png/arm/filter_neon_intrinsics.c
        png/arm/palette_neon_intrinsics.c
    )
    if(ANDROID_ABI STREQUAL "armeabi-v7a")
        list(APPEND PNG_SOURCES png/arm/filter_neon.S)
    endif()
elseif(ANDROID_ABI STREQUAL "x86" OR ANDROID_ABI STREQUAL "x86_64")
    list(APPEND PNG_SOURCES
        png/intel/intel_init.c
        png/intel/filter_sse2_intrinsics.c
    )
endif()

add_library(png STATIC ${PNG_SOURCES})
target_include_directories(png PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/png)
target_compile_options(png PRIVATE ${NDKLIBS_COMMON_FLAGS})
if(ANDROID_ABI STREQUAL "armeabi-v7a" OR ANDROID_ABI STREQUAL "arm64-v8a")
    target_compile_definitions(png PRIVATE PNG_ARM_NEON_OPT=2)
elseif(ANDROID_ABI STREQUAL "x86" OR ANDROID_ABI STREQUAL "x86_64")
    target_compile_definitions(png PRIVATE PNG_INTEL_SSE_OPT=1)
endif()
target_link_libraries(png PUBLIC z m)

# ==============================================================================
# 2. freetype (static, via upstream CMakeLists.txt)
# ==============================================================================
set(BUILD_SHARED_LIBS OFF)
set(DISABLE_FORCE_DEBUG_POSTFIX ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_ZLIB OFF CACHE BOOL "" FORCE)
add_subdirectory(freetype)

# ==============================================================================
# 3. EGLLoader (static)
# ==============================================================================
add_library(EGLLoader STATIC
    GL/GL/EGLLoader.cpp
)
target_include_directories(EGLLoader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/GL)
target_compile_definitions(EGLLoader PRIVATE EGL)
target_compile_options(EGLLoader PRIVATE
    ${NDKLIBS_COMMON_FLAGS}
    -fvisibility-inlines-hidden
    -Wno-unused-value
    -std=c++11
)
target_link_libraries(EGLLoader PUBLIC EGL)

# ==============================================================================
# 4. rcheevos (static)
# ==============================================================================
set(RCHEEVOS_SOURCES
    rcheevos/src/rc_client.c
    rcheevos/src/rc_compat.c
    rcheevos/src/rc_util.c
    rcheevos/src/rc_version.c
    rcheevos/src/rapi/rc_api_common.c
    rcheevos/src/rapi/rc_api_info.c
    rcheevos/src/rapi/rc_api_runtime.c
    rcheevos/src/rapi/rc_api_user.c
    rcheevos/src/rcheevos/alloc.c
    rcheevos/src/rcheevos/condition.c
    rcheevos/src/rcheevos/condset.c
    rcheevos/src/rcheevos/consoleinfo.c
    rcheevos/src/rcheevos/format.c
    rcheevos/src/rcheevos/lboard.c
    rcheevos/src/rcheevos/memref.c
    rcheevos/src/rcheevos/operand.c
    rcheevos/src/rcheevos/richpresence.c
    rcheevos/src/rcheevos/runtime.c
    rcheevos/src/rcheevos/runtime_progress.c
    rcheevos/src/rcheevos/trigger.c
    rcheevos/src/rcheevos/value.c
    rcheevos/src/rhash/hash.c
    rcheevos/src/rhash/hash_disc.c
    rcheevos/src/rhash/hash_encrypted.c
    rcheevos/src/rhash/hash_rom.c
    rcheevos/src/rhash/hash_zip.c
    rcheevos/src/rhash/cdreader.c
    rcheevos/src/rhash/md5.c
    rcheevos/src/rhash/aes.c
)

add_library(rcheevos STATIC ${RCHEEVOS_SOURCES})
target_include_directories(rcheevos
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/rcheevos/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/rcheevos/src
)
target_compile_definitions(rcheevos PRIVATE
    RC_DISABLE_LUA
    RC_CLIENT_SUPPORTS_HASH
    NDEBUG
)
target_compile_options(rcheevos PRIVATE
    ${NDKLIBS_COMMON_FLAGS}
    -fcommon
    -fvisibility=hidden
    -Wno-error=implicit-function-declaration
)

# ==============================================================================
# 5. SDL2_net (static, standalone WITHOUT_SDL)
# ==============================================================================
add_library(SDL2_net STATIC
    SDL_net/src/SDLnet.c
    SDL_net/src/SDLnetTCP.c
    SDL_net/src/SDLnetUDP.c
    SDL_net/src/SDLnetselect.c
)
target_include_directories(SDL2_net
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/SDL_net/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/SDL_net/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/SDL2_stub
)
target_compile_definitions(SDL2_net PRIVATE
    WITHOUT_SDL
    SDL_malloc=malloc
    SDL_realloc=realloc
    SDL_free=free
    SDL_memcpy=memcpy
    SDL_memset=memset
    SDL_vsnprintf=vsnprintf
)
target_compile_options(SDL2_net PRIVATE ${NDKLIBS_COMMON_FLAGS})

# ==============================================================================
# 6. soundtouch (integer samples) & soundtouch_fp (float samples) (static)
# ==============================================================================
set(SOUNDTOUCH_SOURCES
    soundtouch/source/SoundTouch/AAFilter.cpp
    soundtouch/source/SoundTouch/FIFOSampleBuffer.cpp
    soundtouch/source/SoundTouch/FIRFilter.cpp
    soundtouch/source/SoundTouch/cpu_detect_x86.cpp
    soundtouch/source/SoundTouch/sse_optimized.cpp
    soundtouch/source/SoundTouch/RateTransposer.cpp
    soundtouch/source/SoundTouch/SoundTouch.cpp
    soundtouch/source/SoundTouch/InterpolateCubic.cpp
    soundtouch/source/SoundTouch/InterpolateLinear.cpp
    soundtouch/source/SoundTouch/InterpolateShannon.cpp
    soundtouch/source/SoundTouch/TDStretch.cpp
    soundtouch/source/SoundTouch/BPMDetect.cpp
    soundtouch/source/SoundTouch/PeakFinder.cpp
)

if(ANDROID_ABI STREQUAL "x86" OR ANDROID_ABI STREQUAL "x86_64")
    list(APPEND SOUNDTOUCH_SOURCES soundtouch/source/SoundTouch/mmx_optimized.cpp)
endif()

set(SOUNDTOUCH_COMMON_FLAGS -O3 -fdata-sections -ffunction-sections -fexceptions)
if(ANDROID_ABI STREQUAL "armeabi-v7a")
    list(APPEND SOUNDTOUCH_COMMON_FLAGS -mfpu=neon)
endif()

set(SOUNDTOUCH_COMMON_DEFS "")
if(ANDROID_ABI STREQUAL "armeabi-v7a" OR ANDROID_ABI STREQUAL "arm64-v8a")
    list(APPEND SOUNDTOUCH_COMMON_DEFS SOUNDTOUCH_USE_NEON)
endif()

add_library(soundtouch STATIC ${SOUNDTOUCH_SOURCES})
target_include_directories(soundtouch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/soundtouch/include)
target_compile_definitions(soundtouch PRIVATE ${SOUNDTOUCH_COMMON_DEFS} __SOFTFP__ ANDROID)
target_compile_options(soundtouch PRIVATE ${SOUNDTOUCH_COMMON_FLAGS})
target_link_libraries(soundtouch PUBLIC log)

# Note: do NOT define ANDROID here; STTypes.h forces SOUNDTOUCH_INTEGER_SAMPLES
# whenever (__SOFTFP__ && ANDROID) are both defined (e.g., armeabi-v7a).
add_library(soundtouch_fp STATIC ${SOUNDTOUCH_SOURCES})
target_include_directories(soundtouch_fp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/soundtouch/include)
target_compile_definitions(soundtouch_fp PRIVATE ${SOUNDTOUCH_COMMON_DEFS} SOUNDTOUCH_FLOAT_SAMPLES)
target_compile_options(soundtouch_fp PRIVATE ${SOUNDTOUCH_COMMON_FLAGS})
target_link_libraries(soundtouch_fp PUBLIC log)

# ==============================================================================
# 7. miniupnp (static)
# ==============================================================================
set(MINIUPNP_SOURCES
    miniupnp/miniupnpc/src/addr_is_reserved.c
    miniupnp/miniupnpc/src/connecthostport.c
    miniupnp/miniupnpc/src/igd_desc_parse.c
    miniupnp/miniupnpc/src/minisoap.c
    miniupnp/miniupnpc/src/minissdpc.c
    miniupnp/miniupnpc/src/miniupnpc.c
    miniupnp/miniupnpc/src/miniwget.c
    miniupnp/miniupnpc/src/minixml.c
    miniupnp/miniupnpc/src/minixmlvalid.c
    miniupnp/miniupnpc/src/portlistingparse.c
    miniupnp/miniupnpc/src/receivedata.c
    miniupnp/miniupnpc/src/upnpcommands.c
    miniupnp/miniupnpc/src/upnpdev.c
    miniupnp/miniupnpc/src/upnperrors.c
    miniupnp/miniupnpc/src/upnpreplyparse.c
)

add_library(miniupnp STATIC ${MINIUPNP_SOURCES})
target_include_directories(miniupnp
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/miniupnp/miniupnpc/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/miniupnp/miniupnpc/src
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/miniupnp-build
)
target_compile_definitions(miniupnp PRIVATE __STDC_CONSTANT_MACROS MINIUPNP_STATICLIB)
if(ANDROID_ABI STREQUAL "x86")
    target_compile_definitions(miniupnp PRIVATE _M_IX86)
elseif(ANDROID_ABI STREQUAL "x86_64")
    target_compile_definitions(miniupnp PRIVATE _M_X64)
endif()
target_compile_options(miniupnp PRIVATE -O3 -fsigned-char -fno-strict-aliasing -Wall -Wno-multichar)

# ==============================================================================
# 8. libnatpmp (static)
# ==============================================================================
add_library(natpmp STATIC
    libnatpmp/natpmp.c
    libnatpmp/getgateway.c
)
target_include_directories(natpmp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(natpmp PRIVATE ENABLE_STRNATPMPERR)
target_compile_options(natpmp PRIVATE ${NDKLIBS_COMMON_FLAGS})

# ==============================================================================
# 9. zstd (static)
# ==============================================================================
file(GLOB ZSTD_SOURCES
    zstd/lib/common/*.c
    zstd/lib/compress/*.c
    zstd/lib/decompress/*.c
)

add_library(zstd STATIC ${ZSTD_SOURCES})
target_include_directories(zstd
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/zstd/lib
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/zstd/lib/common
)
target_compile_definitions(zstd PRIVATE ZSTD_DISABLE_ASM=1)
target_compile_options(zstd PRIVATE -O3 -fno-omit-frame-pointer)
