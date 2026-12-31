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
option(PLAYFAST_BUILD_TESTS "Build tests" ON)
option(PLAYFAST_BUILD_TOOLS "Build developer tools (playfast-probe)" ON)
option(PLAYFAST_BUILD_INSTALLER "Build Windows native single-file installer (playfast-setup)" ON)
option(PLAYFAST_BUILD_AGENT "Build the optional AI session extension (runtime access is opt-in)" ON)
option(PLAYFAST_BUILD_MICROPHONE "Build microphone capability negotiation for voice and dictation" ON)
set(PF_DEFAULT_SERVER_PORT "36881" CACHE STRING "Default single UDP port for playfast-server (signaling + relay)")
set(PF_DEFAULT_SERVER_ADDRESS "" CACHE STRING "Built-in default signaling & relay server address for client (e.g. relay.example.com:36881; empty = disabled)")
set(PF_DEFAULT_SERVER_KEY "" CACHE STRING "Built-in default signaling & relay server key for client (e.g. pfk_...; empty = disabled)")

# 编译期默认服务器配置：为空时客户端默认不配置服务器；设置时内置到客户端中，但不在设置页展示。
string(STRIP "${PF_DEFAULT_SERVER_ADDRESS}" _pf_builtin_server_address)
string(STRIP "${PF_DEFAULT_SERVER_KEY}" _pf_builtin_server_key)

string(FIND "${_pf_builtin_server_address}" "@" _pf_at_pos)
if(NOT _pf_at_pos EQUAL -1)
    string(SUBSTRING "${_pf_builtin_server_address}" 0 ${_pf_at_pos} _pf_embedded_key)
    math(EXPR _pf_after_at "${_pf_at_pos} + 1")
    string(SUBSTRING "${_pf_builtin_server_address}" ${_pf_after_at} -1 _pf_builtin_server_address)
    string(STRIP "${_pf_embedded_key}" _pf_embedded_key)
    string(STRIP "${_pf_builtin_server_address}" _pf_builtin_server_address)
    if(_pf_embedded_key STREQUAL "" OR _pf_builtin_server_address STREQUAL "")
        message(FATAL_ERROR "PF_DEFAULT_SERVER_ADDRESS has invalid '<key>@<address>' format.")
    endif()
    if(NOT _pf_builtin_server_key STREQUAL "" AND NOT _pf_builtin_server_key STREQUAL "${_pf_embedded_key}")
        message(FATAL_ERROR "PF_DEFAULT_SERVER_KEY conflicts with the key embedded in PF_DEFAULT_SERVER_ADDRESS.")
    endif()
    set(_pf_builtin_server_key "${_pf_embedded_key}")
endif()

if((NOT _pf_builtin_server_address STREQUAL "" AND _pf_builtin_server_key STREQUAL "") OR
   (_pf_builtin_server_address STREQUAL "" AND NOT _pf_builtin_server_key STREQUAL ""))
    message(FATAL_ERROR "PF_DEFAULT_SERVER_ADDRESS and PF_DEFAULT_SERVER_KEY must both be set or both be empty.")
endif()

if(NOT _pf_builtin_server_address STREQUAL "")
    if(NOT _pf_builtin_server_address MATCHES "^[!-?A-~]+$")
        message(FATAL_ERROR "PF_DEFAULT_SERVER_ADDRESS must contain only printable non-whitespace ASCII characters without '@'.")
    endif()
    string(FIND "${_pf_builtin_server_address}" ":" _pf_colon_pos REVERSE)
    if(NOT _pf_colon_pos EQUAL -1)
        string(SUBSTRING "${_pf_builtin_server_address}" 0 ${_pf_colon_pos} _pf_addr_host)
        math(EXPR _pf_after_colon "${_pf_colon_pos} + 1")
        string(SUBSTRING "${_pf_builtin_server_address}" ${_pf_after_colon} -1 _pf_addr_port)
        string(FIND "${_pf_addr_host}" ":" _pf_extra_colon)
        string(LENGTH "${_pf_addr_port}" _pf_addr_port_len)
        if(_pf_addr_host STREQUAL "" OR NOT _pf_extra_colon EQUAL -1
           OR NOT _pf_addr_port MATCHES "^[0-9]+$" OR _pf_addr_port_len GREATER 5)
            message(FATAL_ERROR "PF_DEFAULT_SERVER_ADDRESS has invalid host:port format.")
        endif()
        string(REGEX REPLACE "^0+([0-9])" "\\1" _pf_addr_port_num "${_pf_addr_port}")
        if(_pf_addr_port_num LESS 1 OR _pf_addr_port_num GREATER 65535)
            message(FATAL_ERROR "PF_DEFAULT_SERVER_ADDRESS port must be in range 1..65535.")
        endif()
    endif()

    string(LENGTH "${_pf_builtin_server_key}" _pf_key_len)
    if(_pf_builtin_server_key MATCHES "^pfk_")
        if(NOT _pf_key_len EQUAL 36 OR NOT _pf_builtin_server_key MATCHES "^pfk_[0-9A-Za-z]+$")
            message(FATAL_ERROR "PF_DEFAULT_SERVER_KEY starting with 'pfk_' must be 'pfk_' followed by 32 ASCII letters or digits.")
        endif()
    else()
        if(_pf_key_len LESS 8 OR _pf_key_len GREATER 256 OR NOT _pf_builtin_server_key MATCHES "^[!-?A-~]+$")
            message(FATAL_ERROR "PF_DEFAULT_SERVER_KEY must be 'pfk_' + 32 alnum chars, or 8..256 printable ASCII chars without '@'.")
        endif()
    endif()
    message(STATUS "playfast built-in default server: ${_pf_builtin_server_address} (key configured, hidden in settings)")
else()
    message(STATUS "playfast built-in default server: none")
endif()

string(REPLACE "\\" "\\\\" PF_BUILTIN_SERVER_ADDRESS_CSTR "${_pf_builtin_server_address}")
string(REPLACE "\"" "\\\"" PF_BUILTIN_SERVER_ADDRESS_CSTR "${PF_BUILTIN_SERVER_ADDRESS_CSTR}")
string(REPLACE "\\" "\\\\" PF_BUILTIN_SERVER_KEY_CSTR "${_pf_builtin_server_key}")
string(REPLACE "\"" "\\\"" PF_BUILTIN_SERVER_KEY_CSTR "${PF_BUILTIN_SERVER_KEY_CSTR}")

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/core/src/builtin_server.cpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_server.cpp"
    @ONLY
)

add_library(playfast_builtin_server STATIC
    "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_server.cpp"
)
add_library(playfast::builtin_server ALIAS playfast_builtin_server)
target_include_directories(playfast_builtin_server PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/core/include")
set_target_properties(playfast_builtin_server PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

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
        add_subdirectory(service)
    endif()

    if(PLAYFAST_BUILD_HOST)
        add_subdirectory(host)
    endif()

    if(PLAYFAST_BUILD_SESSION)
        add_subdirectory(session)
    endif()

    if(PLAYFAST_BUILD_APP)
        add_subdirectory(app)
    endif()

    # 唯一面向用户的可执行文件：playfast（Windows: playfast.exe），按子命令动态加载角色模块。
    add_subdirectory(launcher)

    if(WIN32 AND PLAYFAST_BUILD_INSTALLER)
        add_subdirectory(installer)
    endif()

    if(PLAYFAST_BUILD_TOOLS AND WIN32)
        add_subdirectory(tools/probe)
        add_subdirectory(tools/refprobe)
        add_subdirectory(tools/ticker)
        add_subdirectory(tools/relay_bench)
    endif()

    if(PLAYFAST_BUILD_TESTS)
        add_subdirectory(tests)
    endif()
endif()
