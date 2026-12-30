cmake_minimum_required(VERSION 3.22)

project(Audio-Android LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(${M64API_INCLUDE_PATH})

# Find Prefab packages
find_package(oboe REQUIRED CONFIG)
find_package(ndk-libs REQUIRED CONFIG)

add_library(mupen64plus-audio-android SHARED
        src/plugin.cpp
        src/osal_dynamiclib_unix.cpp
        src/AudioHandler.cpp)

target_compile_definitions(mupen64plus-audio-android PRIVATE
        ANDROID
        SOUNDTOUCH_USE_NEON
        SOUNDTOUCH_FLOAT_SAMPLES)

target_compile_options(mupen64plus-audio-android PRIVATE
        -O3
        -ffast-math
        -ftree-vectorize
        -Wall
        -Wextra)

target_link_libraries(mupen64plus-audio-android
        log
        oboe::oboe
        ndk-libs::soundtouch_fp)
