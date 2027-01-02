cmake_minimum_required(VERSION 3.25)

project(playfast VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# 统一可执行文件 playfast 和它的动态角色模块（playfast_ui / playfast_host / playfast_session）
# 全部输出到同一 bin 目录，Windows / Linux / macOS 共享同一套加载约定。
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

option(PLAYFAST_BUILD_APP "Build the Qt Quick UI role module (playfast_ui)" ON)
option(PLAYFAST_BUILD_HOST "Build the host role module (playfast_host)" ON)
option(PLAYFAST_BUILD_SESSION "Build the SDL3 session role module (playfast_session)" ON)
option(PLAYFAST_BUILD_SERVICE "Build the Windows SYSTEM service role module (playfast_service)" ON)
option(PLAYFAST_BUILD_SERVER "Build standalone signaling & high-PPS UDP relay server (playfast-server)" ON)
option(PLAYFAST_SERVER_ONLY "Build only playfast-server (minimal dependencies: OpenSSL + OS sockets, ideal for Linux VPS)" OFF)
option(PLAYFAST_SERVER_STATIC "Build playfast-server as a fully static Linux musl executable" OFF)
if(PLAYFAST_SERVER_STATIC AND NOT WIN32)
    set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()
option(PLAYFAST_BUILD_TESTS "Build tests" ON)
option(PLAYFAST_BUILD_TOOLS "Build developer tools (playfast-probe)" ON)
option(PLAYFAST_BUILD_INSTALLER "Build Windows native single-file installer (playfast-setup)" ON)
option(PLAYFAST_BUILD_AGENT "Build the optional AI session extension (runtime access is opt-in)" ON)
option(PLAYFAST_BUILD_MICROPHONE "Build microphone capability negotiation for voice and dictation" ON)
set(_PF_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlayfastBuiltinServer.cmake")

if(MSVC)
    add_compile_options(/W4 /utf-8 $<$<COMPILE_LANGUAGE:CXX>:/permissive-> $<$<NOT:$<CONFIG:Debug>>:/Gy>)
    # RelWithDebInfo 默认带 /INCREMENTAL，会导致 /OPT:REF /OPT:ICF 失效或触发 LNK4075；
    # 替换为 /INCREMENTAL:NO 并在非 Debug 构建开启死代码裁剪与 COMDAT 折叠（保留 PDB 调试信息）。
    foreach(_pf_flag_var
            CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO
            CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO
            CMAKE_MODULE_LINKER_FLAGS_RELWITHDEBINFO)
        if(DEFINED ${_pf_flag_var})
            string(REPLACE "/INCREMENTAL:NO" "" ${_pf_flag_var} "${${_pf_flag_var}}")
            string(REPLACE "/INCREMENTAL" "" ${_pf_flag_var} "${${_pf_flag_var}}")
            set(${_pf_flag_var} "${${_pf_flag_var}} /INCREMENTAL:NO")
        endif()
    endforeach()
    add_link_options(
        $<$<NOT:$<CONFIG:Debug>>:/INCREMENTAL:NO>
        $<$<NOT:$<CONFIG:Debug>>:/OPT:REF>
        $<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>
    )
else()
    add_compile_options(-Wall -Wextra)
endif()

if(NOT PLAYFAST_SERVER_ONLY AND PLAYFAST_BUILD_TESTS)
    enable_testing()
endif()
if(NOT PLAYFAST_SERVER_ONLY AND (PLAYFAST_BUILD_AGENT OR PLAYFAST_BUILD_MICROPHONE))
    add_subdirectory(agent)
endif()
add_subdirectory(core)

if(PLAYFAST_BUILD_SERVER OR PLAYFAST_SERVER_ONLY)
    add_subdirectory(server)
endif()

if(NOT PLAYFAST_SERVER_ONLY)
    if(WIN32 AND PLAYFAST_BUILD_SERVICE)
        add_subdirectory(desktop/service)
    endif()

    if(PLAYFAST_BUILD_HOST)
        add_subdirectory(desktop/host)
    endif()

    if(PLAYFAST_BUILD_SESSION)
        add_subdirectory(desktop/session)
    endif()

    if(PLAYFAST_BUILD_APP)
        add_subdirectory(desktop/app)
    endif()

    # 唯一面向用户的可执行文件：playfast（Windows: playfast.exe），按子命令动态加载角色模块。
    add_subdirectory(desktop/launcher)

    if(WIN32 AND PLAYFAST_BUILD_INSTALLER)
        add_subdirectory(desktop/installer)
    endif()

    if(PLAYFAST_BUILD_TOOLS AND WIN32)
        add_subdirectory(tests/tools/probe)
        add_subdirectory(tests/tools/refprobe)
        add_subdirectory(tests/tools/ticker)
        add_subdirectory(tests/tools/relay_bench)
    endif()

    if(PLAYFAST_BUILD_TESTS)
        add_subdirectory(tests)
    endif()
endif()
