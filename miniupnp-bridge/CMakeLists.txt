cmake_minimum_required(VERSION 3.22)

project( Miniupnp-bridge )

add_definitions(-DANDROID)

find_package(ndk-libs REQUIRED CONFIG)

SET(CMAKE_CXX_FLAGS  "${CMAKE_CXX_FLAGS} -O3 -DWITH_UPNP")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED YES)

add_library (miniupnp-bridge SHARED
        src/PortManager.cpp
        src/PortManagerNatPmp.cpp)

target_compile_definitions(miniupnp-bridge PUBLIC -DANDROID)

target_link_libraries(miniupnp-bridge log ndk-libs::miniupnp ndk-libs::natpmp)
