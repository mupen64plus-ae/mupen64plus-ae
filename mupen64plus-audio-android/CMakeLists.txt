cmake_minimum_required(VERSION 3.22)

project( Audio-Android )

add_definitions(-DANDROID)

include_directories(${M64API_INCLUDE_PATH})

# Find Prefab packages
find_package (oboe REQUIRED CONFIG)
find_package (ndk-libs REQUIRED CONFIG)

SET(CMAKE_CXX_FLAGS  "${CMAKE_CXX_FLAGS} -O3 -ffast-math")

add_library (mupen64plus-audio-android SHARED
        src/plugin.cpp
        src/osal_dynamiclib_unix.cpp
        src/AudioHandler.cpp
        src/RingBufferPool.cpp)
target_compile_definitions(mupen64plus-audio-android PUBLIC -D__SOFTFP__ -DSOUNDTOUCH_USE_NEON -DANDROID)

# Specify the libraries which our native library is dependent on, including Oboe
target_link_libraries(mupen64plus-audio-android log oboe::oboe ndk-libs::soundtouch)

# Build our own native library
add_library (mupen64plus-audio-android-fp SHARED
        src/plugin.cpp
        src/osal_dynamiclib_unix.cpp
        src/AudioHandler.cpp
        src/RingBufferPool.cpp)
target_compile_definitions(mupen64plus-audio-android-fp PUBLIC -DFP_ENABLED -DSOUNDTOUCH_USE_NEON -DSOUNDTOUCH_FLOAT_SAMPLES -DANDROID)

# Specify the libraries which our native library is dependent on, including Oboe
target_link_libraries(mupen64plus-audio-android-fp log oboe::oboe ndk-libs::soundtouch_fp)