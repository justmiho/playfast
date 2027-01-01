# 共享模块：编译期内置默认服务器地址校验与 playfast::builtin_server 目标生成。
# 供根 CMakeLists.txt（桌面/服务端）与 android/app/src/main/cpp/CMakeLists.txt（Android）共用。
# 调用前可设置 _PF_REPO_ROOT 指向仓库根目录；未设置时默认取 CMAKE_CURRENT_SOURCE_DIR。

if(NOT DEFINED _PF_REPO_ROOT OR _PF_REPO_ROOT STREQUAL "")
    set(_PF_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

set(PF_DEFAULT_SERVER_PORT "36881" CACHE STRING "Default single port for playfast-server (UDP signaling/relay + TCP HTTPS)")
set(PF_DEFAULT_SERVER_ADDRESS "" CACHE STRING "Built-in default server address prefilled for account login (e.g. relay.example.com:36881; empty = disabled)")

string(STRIP "${PF_DEFAULT_SERVER_ADDRESS}" _pf_builtin_server_address)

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
    message(STATUS "playfast built-in default server address: ${_pf_builtin_server_address}")
else()
    message(STATUS "playfast built-in default server: none")
endif()

string(REPLACE "\\" "\\\\" PF_BUILTIN_SERVER_ADDRESS_CSTR "${_pf_builtin_server_address}")
string(REPLACE "\"" "\\\"" PF_BUILTIN_SERVER_ADDRESS_CSTR "${PF_BUILTIN_SERVER_ADDRESS_CSTR}")

configure_file(
    "${_PF_REPO_ROOT}/core/src/builtin_server.cpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_server.cpp"
    @ONLY
)

if(NOT TARGET playfast_builtin_server)
    add_library(playfast_builtin_server STATIC
        "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_server.cpp"
    )
    add_library(playfast::builtin_server ALIAS playfast_builtin_server)
    target_include_directories(playfast_builtin_server PUBLIC "${_PF_REPO_ROOT}/core/include")
    set_target_properties(playfast_builtin_server PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
endif()
