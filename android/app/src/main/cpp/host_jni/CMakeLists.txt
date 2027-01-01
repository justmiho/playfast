cmake_minimum_required(VERSION 3.22)

project(playfast_client_jni_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(PF_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.." ABSOLUTE)

if(NOT PF_JAVA_HOME)
    set(PF_JAVA_HOME "$ENV{JAVA_HOME}")
endif()
if(NOT PF_JAVA_HOME)
    message(FATAL_ERROR "PF_JAVA_HOME or JAVA_HOME must be set to compile playfast_client_jni for host JVM tests.")
endif()

add_library(playfast_client_jni SHARED
    "${PF_REPO_ROOT}/core/src/client/agent_client_core.cpp"
    "${PF_REPO_ROOT}/core/src/client/device_history_core.cpp"
    "${PF_REPO_ROOT}/core/src/client/json_lite.cpp"
    "${PF_REPO_ROOT}/core/src/client/server_auth_core.cpp"
    "${PF_REPO_ROOT}/core/src/client/session_error_core.cpp"
    "${PF_REPO_ROOT}/core/src/client/sha256.cpp"
    "${PF_REPO_ROOT}/core/src/client/stream_prefs_core.cpp"
    "${PF_REPO_ROOT}/core/src/client/update_manifest_core.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../playfast_client_jni.cpp"
)

target_include_directories(playfast_client_jni PRIVATE
    "${PF_REPO_ROOT}/core/include"
    "${PF_REPO_ROOT}/core/src"
    "${PF_JAVA_HOME}/include"
)

if(WIN32)
    target_include_directories(playfast_client_jni PRIVATE "${PF_JAVA_HOME}/include/win32")
    target_compile_options(playfast_client_jni PRIVATE /W4 /utf-8 /permissive-)
elseif(APPLE)
    target_include_directories(playfast_client_jni PRIVATE "${PF_JAVA_HOME}/include/darwin")
    target_compile_options(playfast_client_jni PRIVATE -Wall -Wextra)
else()
    target_include_directories(playfast_client_jni PRIVATE "${PF_JAVA_HOME}/include/linux")
    target_compile_options(playfast_client_jni PRIVATE -Wall -Wextra)
endif()
