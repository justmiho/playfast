# playfast core：采集 / 编码 / 传输 / 解码 / 输入都放在这里。
# 约束：不依赖任何 GUI 框架（Qt、SDL 都不行），对外只暴露 include/playfast/core.h 里的 C API。
#
# 目标拆分（避免无关角色进程导入 FFmpeg / VPL / Opus / ngtcp2 / D3D11）：
#   - playfast::identity     ：版本 / 日志 / 持久设备身份（仅依赖 OpenSSL::Crypto + advapi32，供 UI 与各角色共用）
#   - playfast::host_core    ：被控端采集 / 编码 / 传输 / 音频 / 输入（不链接 FFmpeg）
#   - playfast::session_core ：控制端解码 / 传输 / 音频 / 输入（唯一链接 FFmpeg 的目标；含 host_core 以支持 --loopback）
#   - playfast::core         ：完整聚合接口目标（兼容测试与工具目标）

find_package(OpenSSL REQUIRED)

# 纯标准库 JSON DOM（零外部依赖，同时供 playfast-server、wan_proto 与 client_common 共用，杜绝符号重复）。
add_library(playfast_json_lite STATIC
    src/client/json_lite.cpp
    src/client/json_lite.h
)
add_library(playfast::json_lite ALIAS playfast_json_lite)
target_include_directories(playfast_json_lite PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
set_target_properties(playfast_json_lite PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# 纯跨平台 WAN 信令 / 打洞 / 4 字节中继协议库（仅依赖 OpenSSL::Crypto，供 playfast_core 与独立 playfast-server 共用）。
add_library(playfast_wan_proto STATIC
    src/net/wan_protocol.cpp
    src/net/wan_protocol.h
)
add_library(playfast::wan_proto ALIAS playfast_wan_proto)
target_include_directories(playfast_wan_proto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(playfast_wan_proto PUBLIC PF_DEFAULT_SERVER_PORT=${PF_DEFAULT_SERVER_PORT})
target_link_libraries(playfast_wan_proto PUBLIC OpenSSL::Crypto playfast::json_lite)

if(PLAYFAST_SERVER_ONLY)
    return()
endif()

# 1) 极轻量身份/版本/日志库：零音视频、零网络、零 GPU 依赖。
add_library(playfast_identity STATIC
    include/playfast/core.h
    src/core_identity.cpp
    src/log.cpp
    src/log.h
    src/net/identity.cpp
    src/net/identity.h
)
add_library(playfast::identity ALIAS playfast_identity)
target_include_directories(playfast_identity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(playfast_identity PRIVATE PF_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(playfast_identity PRIVATE OpenSSL::Crypto)
if(WIN32)
    # advapi32：设备身份读取 MachineGuid 与私钥文件 DACL 保护。
    target_link_libraries(playfast_identity PRIVATE advapi32)
endif()

# 1.5) 纯跨平台控制端业务逻辑库（零 Qt / Win32 / JNI / OpenSSL / FFmpeg / SDL3 依赖）：
#      统一 AI 会话状态机与设置清洗、设备历史与路由校验、更新清单解析与 FIPS 180-4 SHA-256。
add_library(playfast_client_common STATIC
    include/playfast/client_common.h
    include/playfast/server_key.h
    src/client/agent_client_core.cpp
    src/client/device_history_core.cpp
    src/client/server_auth_core.cpp
    src/client/session_error_core.cpp
    src/client/sha256.cpp
    src/client/sha256.h
    src/client/stream_prefs_core.cpp
    src/client/update_manifest_core.cpp
    src/client/utf8_util.h
)
add_library(playfast::client_common ALIAS playfast_client_common)
target_include_directories(playfast_client_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(playfast_client_common PUBLIC playfast::json_lite)
set_target_properties(playfast_client_common PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# 1.6) 跨平台 TLS 1.3 + SPKI 指纹钉扎 / 裸 IP TOFU HTTPS 客户端（供桌面 UI、Windows 服务、Android JNI 与服务端测试共用）。
add_library(playfast_https_client STATIC
    src/net/server_account_client.cpp
    src/net/server_account_client.h
    src/net/server_https_client.cpp
    src/net/server_https_client.h
)
add_library(playfast::https_client ALIAS playfast_https_client)
target_include_directories(playfast_https_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(playfast_https_client PUBLIC playfast::wan_proto playfast::client_common OpenSSL::SSL OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(playfast_https_client PRIVATE ws2_32 crypt32)
endif()
set_target_properties(playfast_https_client PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

find_package(ngtcp2 CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)

if(TARGET ngtcp2::ngtcp2)
    set(_pf_ngtcp2_target ngtcp2::ngtcp2)
elseif(TARGET ngtcp2::ngtcp2_static)
    set(_pf_ngtcp2_target ngtcp2::ngtcp2_static)
else()
    message(FATAL_ERROR "ngtcp2 CMake target not found")
endif()

# vcpkg 里的 ngtcp2Targets.cmake 只导出了 ngtcp2::ngtcp2 / ngtcp2::ngtcp2_static，没有导出 ngtcp2_crypto_ossl，
# 按 ngtcp2 所在的 lib 目录分别找 Release / Debug 对应的库（兼容 Windows DLL implib 与 Android/Linux 静态 .a）。
get_target_property(_pf_ngtcp2_lib_rel ${_pf_ngtcp2_target} IMPORTED_IMPLIB_RELEASE)
if(NOT _pf_ngtcp2_lib_rel)
    get_target_property(_pf_ngtcp2_lib_rel ${_pf_ngtcp2_target} IMPORTED_LOCATION_RELEASE)
endif()
if(NOT _pf_ngtcp2_lib_rel)
    get_target_property(_pf_ngtcp2_lib_rel ${_pf_ngtcp2_target} IMPORTED_LOCATION)
endif()
get_target_property(_pf_ngtcp2_lib_dbg ${_pf_ngtcp2_target} IMPORTED_IMPLIB_DEBUG)
if(NOT _pf_ngtcp2_lib_dbg)
    get_target_property(_pf_ngtcp2_lib_dbg ${_pf_ngtcp2_target} IMPORTED_LOCATION_DEBUG)
endif()
get_filename_component(_pf_ngtcp2_dir_rel "${_pf_ngtcp2_lib_rel}" DIRECTORY)
get_filename_component(_pf_ngtcp2_dir_dbg "${_pf_ngtcp2_lib_dbg}" DIRECTORY)

find_library(PF_NGTCP2_CRYPTO_OSSL_RELEASE
    NAMES ngtcp2_crypto_ossl
    HINTS "${_pf_ngtcp2_dir_rel}"
    NO_DEFAULT_PATH
)
find_library(PF_NGTCP2_CRYPTO_OSSL_DEBUG
    NAMES ngtcp2_crypto_ossl
    HINTS "${_pf_ngtcp2_dir_dbg}"
    NO_DEFAULT_PATH
)
if(NOT PF_NGTCP2_CRYPTO_OSSL_RELEASE)
    find_library(PF_NGTCP2_CRYPTO_OSSL_RELEASE NAMES ngtcp2_crypto_ossl REQUIRED)
endif()
if(NOT PF_NGTCP2_CRYPTO_OSSL_DEBUG)
    set(PF_NGTCP2_CRYPTO_OSSL_DEBUG "${PF_NGTCP2_CRYPTO_OSSL_RELEASE}")
endif()

# 2) 公共传输/协议/音频内部库（host_core 与 session_core 共用，避免重复编译）。
add_library(playfast_net_common STATIC
    src/net/abr_controller.cpp
    src/net/abr_controller.h
    src/net/audio_channel.cpp
    src/net/audio_channel.h
    src/net/bind_error.h
    src/net/clipboard_filter.h
    src/net/clock_sync.h
    src/net/control_protocol.cpp
    src/net/control_protocol.h
    src/net/cursor_shape.cpp
    src/net/cursor_shape.h
    src/net/fec.cpp
    src/net/fec.h
    src/net/input_arbiter.cpp
    src/net/input_arbiter.h
    src/net/input_channel.cpp
    src/net/input_channel.h
    src/net/media_crypto.cpp
    src/net/media_crypto.h
    src/net/media_packet.cpp
    src/net/media_packet.h
    src/net/nat_traversal.cpp
    src/net/nat_traversal.h
    src/net/net_sim.cpp
    src/net/net_sim.h
    src/net/quic_control.cpp
    src/net/quic_control.h
    src/net/spake2.cpp
    src/net/spake2.h
    src/net/stun_client.cpp
    src/net/stun_client.h
    src/net/udp_socket.h
)
target_include_directories(playfast_net_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(TARGET playfast_agent)
    # Keep the private QUIC headers consistent for both roles and protocol tests.
    target_link_libraries(playfast_net_common PUBLIC playfast::agent)
    target_compile_definitions(playfast_net_common PUBLIC PF_HAS_AGENT_SESSION=1)
endif()
target_link_libraries(playfast_net_common PUBLIC
    playfast::identity
    playfast::wan_proto
)
target_link_libraries(playfast_net_common PRIVATE
    $<$<CONFIG:Debug>:${PF_NGTCP2_CRYPTO_OSSL_DEBUG}>$<$<NOT:$<CONFIG:Debug>>:${PF_NGTCP2_CRYPTO_OSSL_RELEASE}>
    ${_pf_ngtcp2_target}
    OpenSSL::SSL
    OpenSSL::Crypto
    Opus::opus
)

if(WIN32)
    # 3) 被控端核心库：采集 + 硬件编码 + 传输 + 音频 + 输入，严禁链接 FFmpeg。
    add_library(playfast_host_core STATIC
        src/core_host.cpp
        src/encoder.h
        src/session.h
    )
    add_library(playfast::host_core ALIAS playfast_host_core)
    target_link_libraries(playfast_host_core PUBLIC playfast::identity)
    target_link_libraries(playfast_host_core PRIVATE playfast_net_common)

    # 4) 控制端核心库：硬件解码 + 传输 + 音频 + 输入，唯一链接 FFmpeg 的目标。
    #    链接 playfast::host_core 以支持 pf_session_config.loopback 进程内回环模式。
    add_library(playfast_session_core STATIC
        src/core_session.cpp
        src/decoder.h
        src/session.h
        src/stream_client.cpp
    )
    add_library(playfast::session_core ALIAS playfast_session_core)
    target_link_libraries(playfast_session_core PUBLIC playfast::host_core)
    target_link_libraries(playfast_session_core PRIVATE playfast_net_common)

    # 解码：libavcodec（LGPL 配置，动态链接），只走 D3D11VA 硬解。
    find_package(FFMPEG REQUIRED)
    # Intel 编解码：VPL dispatcher（MIT）。它在运行时去找显卡驱动自带的 GPU runtime。
    find_package(VPL CONFIG REQUIRED)
    # NVIDIA NVENC / NVDEC 与 AMD AMF 仅用 MIT 许可的头文件，运行时从 System32 动态加载驱动 DLL。
    find_path(FFNVCODEC_INCLUDE_DIR NAMES ffnvcodec/nvEncodeAPI.h REQUIRED)
    find_path(AMF_INCLUDE_DIR NAMES AMF/core/Factory.h REQUIRED)
    # 主机端 BGRA->AYUV 4:4:4 色彩空间转换着色器在构建期用 Windows SDK 的 fxc 预编译成字节码头文件。
    find_program(PF_CORE_FXC_EXECUTABLE fxc
        HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkVerBinPath}/x86"
        REQUIRED)

    set(_pf_core_shader_src ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/bgra_to_ayuv.hlsl)
    set(_pf_core_shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
    file(MAKE_DIRECTORY ${_pf_core_shader_dir})

    add_custom_command(
        OUTPUT ${_pf_core_shader_dir}/bgra_to_ayuv_vs.h
        COMMAND ${PF_CORE_FXC_EXECUTABLE} /nologo /O3 /T vs_4_0 /E vs_main /Vn g_bgra_to_ayuv_vs
                /Fh ${_pf_core_shader_dir}/bgra_to_ayuv_vs.h ${_pf_core_shader_src}
        DEPENDS ${_pf_core_shader_src}
        COMMENT "Compiling core shader bgra_to_ayuv_vs.h"
        VERBATIM)
    add_custom_command(
        OUTPUT ${_pf_core_shader_dir}/bgra_to_ayuv_ps.h
        COMMAND ${PF_CORE_FXC_EXECUTABLE} /nologo /O3 /T ps_4_0 /E ps_main /Vn g_bgra_to_ayuv_ps
                /Fh ${_pf_core_shader_dir}/bgra_to_ayuv_ps.h ${_pf_core_shader_src}
        DEPENDS ${_pf_core_shader_src}
        COMMENT "Compiling core shader bgra_to_ayuv_ps.h"
        VERBATIM)

    target_sources(playfast_net_common PRIVATE
        src/net/udp_socket_win.cpp
        src/win/d3d11_util.cpp
        src/win/d3d11_util.h
    )
    # winmm：会话活跃期 1 ms 定时器精度（HighResolutionTimer）与坏网络模拟（net_sim）用到 timeBeginPeriod。
    target_link_libraries(playfast_net_common PRIVATE d3d11 dxgi ws2_32 iphlpapi winmm)

    target_sources(playfast_host_core PRIVATE
        src/win/amf_encoder.cpp
        src/win/amf_encoder.h
        src/win/clipboard_monitor.cpp
        src/win/clipboard_monitor.h
        src/win/desktop_util.cpp
        src/win/desktop_util.h
        src/win/display_mode.cpp
        src/win/display_mode.h
        src/win/dxgi_capture.cpp
        src/win/dxgi_capture.h
        src/win/file_transfer_win.cpp
        src/win/file_transfer_win.h
        src/win/hw_encoder.cpp
        src/win/hw_encoder.h
        src/win/input_injector.cpp
        src/win/input_injector.h
        src/win/local_input_monitor.cpp
        src/win/local_input_monitor.h
        src/win/nvenc_encoder.cpp
        src/win/nvenc_encoder.h
        src/win/privacy_screen.cpp
        src/win/privacy_screen.h
        src/win/stream_host.cpp
        src/win/video_converter.cpp
        src/win/video_converter.h
        src/win/vpl_encoder.cpp
        src/win/vpl_encoder.h
        src/win/wasapi_capture.cpp
        src/win/wasapi_capture.h
        ${_pf_core_shader_dir}/bgra_to_ayuv_vs.h
        ${_pf_core_shader_dir}/bgra_to_ayuv_ps.h
    )
    target_include_directories(playfast_host_core PRIVATE ${_pf_core_shader_dir})
    target_include_directories(playfast_host_core SYSTEM PRIVATE ${FFNVCODEC_INCLUDE_DIR} ${AMF_INCLUDE_DIR})
    # ole32：WASAPI Loopback COM 接口（CoInitializeEx / CoCreateInstance / CoTaskMemFree）；
    # user32 + advapi32 + wtsapi32：桌面切换、锁屏状态检测（WTSSessionInfoEx）、UIPI 检测与输入注入。
    target_link_libraries(playfast_host_core PRIVATE VPL::dispatcher d3d11 dxgi ole32 user32 gdi32 shell32 windowscodecs uuid advapi32 wtsapi32)

    target_sources(playfast_session_core PRIVATE
        src/win/amf_decoder.cpp
        src/win/amf_decoder.h
        src/win/d3d11va_decoder.cpp
        src/win/d3d11va_decoder.h
        src/win/hw_decoder.cpp
        src/win/hw_decoder.h
        src/win/nvdec_decoder.cpp
        src/win/nvdec_decoder.h
        src/win/vpl_decoder.cpp
        src/win/vpl_decoder.h
    )
    target_include_directories(playfast_session_core PRIVATE ${FFMPEG_INCLUDE_DIRS})
    target_include_directories(playfast_session_core SYSTEM PRIVATE ${FFNVCODEC_INCLUDE_DIR} ${AMF_INCLUDE_DIR})
    target_link_directories(playfast_session_core PRIVATE ${FFMPEG_LIBRARY_DIRS})
    # dxguid：D3D11VA 解码 profile GUID 定义（用于硬件解码能力探测）。
    target_link_libraries(playfast_session_core PRIVATE ${FFMPEG_LIBRARIES} VPL::dispatcher d3d11 dxgi dxguid)
elseif(ANDROID)
    # Android 控制端：纯 POSIX socket + NDK AMediaCodec 零拷贝硬解；不构建 host_core，严禁引入 FFmpeg/SDL3/Qt。
    target_sources(playfast_net_common PRIVATE
        src/net/udp_socket_posix.cpp
    )

    add_library(playfast_session_core STATIC
        src/android/mediacodec_decoder.cpp
        src/android/mediacodec_decoder.h
        src/core_host.cpp
        src/core_session.cpp
        src/decoder.h
        src/session.h
        src/stream_client.cpp
    )
    add_library(playfast::session_core ALIAS playfast_session_core)
    target_link_libraries(playfast_session_core PUBLIC playfast::identity)
    target_link_libraries(playfast_session_core PRIVATE playfast_net_common mediandk android)
else()
    target_sources(playfast_net_common PRIVATE
        src/net/udp_socket_posix.cpp
    )

    add_library(playfast_host_core STATIC
        src/core_host.cpp
        src/encoder.h
        src/session.h
    )
    add_library(playfast::host_core ALIAS playfast_host_core)
    target_link_libraries(playfast_host_core PUBLIC playfast::identity)
    target_link_libraries(playfast_host_core PRIVATE playfast_net_common)

    add_library(playfast_session_core STATIC
        src/core_session.cpp
        src/decoder.h
        src/session.h
    )
    add_library(playfast::session_core ALIAS playfast_session_core)
    target_link_libraries(playfast_session_core PUBLIC playfast::host_core)
    target_link_libraries(playfast_session_core PRIVATE playfast_net_common)
endif()

# 5) 聚合兼容目标：供测试与工具使用。
add_library(playfast_core INTERFACE)
add_library(playfast::core ALIAS playfast_core)
target_link_libraries(playfast_core INTERFACE playfast::session_core playfast_net_common)
