cmake_minimum_required(VERSION 3.25)

set(PF_APP_VERSION "0.1.1" CACHE STRING "Playfast application version string")
string(REGEX MATCH "^[0-9]+(\\.[0-9]+){0,3}" _pf_cmake_ver "${PF_APP_VERSION}")
if(_pf_cmake_ver STREQUAL "")
    set(_pf_cmake_ver "0.1.1")
endif()
project(playfast_android_jni VERSION ${_pf_cmake_ver} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_filename_component(PF_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)

# 指向 vcpkg arm64-android 静态依赖目录（OpenSSL / ngtcp2 / Opus，严禁 Qt/SDL3/FFmpeg）。
if(NOT DEFINED PF_VCPKG_INSTALLED_DIR OR PF_VCPKG_INSTALLED_DIR STREQUAL "")
    set(PF_VCPKG_INSTALLED_DIR "${PF_REPO_ROOT}/out/cache/vcpkg-android" CACHE PATH "Android vcpkg installed root")
endif()
set(_pf_android_deps "${PF_VCPKG_INSTALLED_DIR}/arm64-android")

if(EXISTS "${_pf_android_deps}")
    list(PREPEND CMAKE_PREFIX_PATH "${_pf_android_deps}")
    list(PREPEND CMAKE_FIND_ROOT_PATH "${_pf_android_deps}")
    set(OPENSSL_ROOT_DIR "${_pf_android_deps}" CACHE PATH "" FORCE)
    set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()

set(PLAYFAST_SERVER_ONLY OFF CACHE BOOL "" FORCE)
set(PLAYFAST_BUILD_AGENT ON CACHE BOOL "" FORCE)
set(PLAYFAST_BUILD_MICROPHONE ON CACHE BOOL "" FORCE)
set(PLAYFAST_BUILD_TESTS OFF CACHE BOOL "" FORCE)

# 复用根仓库内置默认服务器生成逻辑（可通过 Gradle/CMake 传入 PF_DEFAULT_SERVER_ADDRESS/KEY）。
set(_PF_REPO_ROOT "${PF_REPO_ROOT}")
include("${PF_REPO_ROOT}/cmake/PlayfastBuiltinServer.cmake")

add_subdirectory("${PF_REPO_ROOT}/agent" "${CMAKE_CURRENT_BINARY_DIR}/agent")
add_subdirectory("${PF_REPO_ROOT}/core" "${CMAKE_CURRENT_BINARY_DIR}/core")
if(TARGET playfast_identity)
    set_target_properties(playfast_identity PROPERTIES
        COMPILE_DEFINITIONS "PF_VERSION_STRING=\"${PF_APP_VERSION}\""
    )
endif()

add_library(playfast_jni SHARED
    playfast_jni.cpp
    playfast_client_jni.cpp
    aaudio_player.cpp
    aaudio_player.h
    aaudio_mic_capture.cpp
    aaudio_mic_capture.h
)

target_include_directories(playfast_jni PRIVATE
    "${PF_REPO_ROOT}/core/include"
    "${PF_REPO_ROOT}/core/src"
    "${PF_REPO_ROOT}/agent"
)

target_compile_options(playfast_jni PRIVATE
    -Wall -Wextra -fvisibility=hidden -ffunction-sections -fdata-sections
)

target_link_options(playfast_jni PRIVATE
    -Wl,--gc-sections
    -Wl,--exclude-libs,ALL
)

target_link_libraries(playfast_jni PRIVATE
    playfast::session_core
    playfast::https_client
    playfast::client_common
    playfast::builtin_server
    playfast::agent
    aaudio
    mediandk
    android
    log
)
