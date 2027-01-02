# 故意用 C 写：顺带验证 core.h 真的是一个合法的 C 头文件，而不只是 "extern C 的 C++"。
add_executable(core_smoke core_smoke.c)
target_link_libraries(core_smoke PRIVATE playfast::core)

add_test(NAME core_smoke COMMAND core_smoke)

add_executable(client_common_test client_common_test.cpp)
target_include_directories(client_common_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
target_compile_definitions(client_common_test PRIVATE PF_REPO_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(client_common_test PRIVATE playfast::client_common)
add_test(NAME client_common_test COMMAND client_common_test)

if(WIN32 AND TARGET playfast_ui)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Quick)
    if(TARGET Qt6::qmltestrunner)
        add_test(NAME home_page_test COMMAND Qt6::qmltestrunner -input ${CMAKE_CURRENT_SOURCE_DIR}/qml -platform offscreen)
        set_tests_properties(home_page_test PROPERTIES TIMEOUT 45 ENVIRONMENT "QT_QUICK_CONTROLS_STYLE=Fusion;QT_QUICK_BACKEND=software")
    endif()
    add_executable(qml_metaobject_test qml_metaobject_test.cpp)
    target_compile_definitions(qml_metaobject_test PRIVATE PF_REPO_ROOT="${PROJECT_SOURCE_DIR}")
    target_link_libraries(qml_metaobject_test PRIVATE Qt6::Core)
    add_dependencies(qml_metaobject_test playfast_ui)
    add_test(NAME qml_metaobject_test COMMAND qml_metaobject_test)
    set_tests_properties(qml_metaobject_test PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(device_history_test device_history_test.cpp ${PROJECT_SOURCE_DIR}/desktop/app/DeviceHistory.cpp)
    target_include_directories(device_history_test PRIVATE ${PROJECT_SOURCE_DIR}/desktop/app ${PROJECT_SOURCE_DIR}/core/include)
    target_link_libraries(device_history_test PRIVATE Qt6::Core playfast::client_common playfast::builtin_server crypt32)
    add_test(NAME device_history_test COMMAND device_history_test)
    set_tests_properties(device_history_test PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(agent_settings_test agent_settings_test.cpp ${PROJECT_SOURCE_DIR}/desktop/app/AgentSettings.cpp)
    target_include_directories(agent_settings_test PRIVATE ${PROJECT_SOURCE_DIR}/desktop/app ${PROJECT_SOURCE_DIR}/core/include)
    target_link_libraries(agent_settings_test PRIVATE Qt6::Core playfast::client_common crypt32)
    add_test(NAME agent_settings_test COMMAND agent_settings_test)
    set_tests_properties(agent_settings_test PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(auto_update_test
        auto_update_test.cpp
        ${PROJECT_SOURCE_DIR}/desktop/app/PackageManager.h
        ${PROJECT_SOURCE_DIR}/desktop/app/PackageManager.cpp
    )
    set_target_properties(auto_update_test PROPERTIES AUTOMOC ON)
    target_include_directories(auto_update_test PRIVATE ${PROJECT_SOURCE_DIR}/desktop/app ${PROJECT_SOURCE_DIR}/core/include)
    target_link_libraries(auto_update_test PRIVATE Qt6::Core playfast::client_common winhttp bcrypt shell32 advapi32 user32 ws2_32)
    add_dependencies(auto_update_test playfast)
    add_test(NAME auto_update_test COMMAND auto_update_test)
    set_tests_properties(auto_update_test PROPERTIES TIMEOUT 45
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_executable(window_resize_test window_resize_test.cpp)
    target_link_libraries(window_resize_test PRIVATE Qt6::Quick user32 comctl32)
    add_dependencies(window_resize_test playfast_ui)
    add_test(NAME window_resize_test COMMAND window_resize_test)
    set_tests_properties(window_resize_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

if(WIN32 AND PLAYFAST_BUILD_INSTALLER)
    add_executable(installer_test installer_test.cpp)
    target_compile_definitions(installer_test PRIVATE UNICODE _UNICODE)
    target_link_libraries(installer_test PRIVATE user32 advapi32)
    if(MSVC)
        target_link_options(installer_test PRIVATE /ENTRY:wmainCRTStartup)
    endif()
    add_dependencies(installer_test playfast_installer playfast_packer)
    add_test(NAME installer_test COMMAND installer_test)
    set_tests_properties(installer_test PROPERTIES TIMEOUT 60)

    add_executable(uninstaller_test uninstaller_test.cpp)
    target_compile_definitions(uninstaller_test PRIVATE UNICODE _UNICODE)
    target_link_libraries(uninstaller_test PRIVATE user32 ole32 uuid)
    add_dependencies(uninstaller_test playfast_uninstaller)
    add_test(NAME uninstaller_test COMMAND uninstaller_test)
    set_tests_properties(uninstaller_test PROPERTIES TIMEOUT 60)
endif()

# 媒体包的分包 / 重组。测的是 core 的内部头文件，所以要能看到 core/src。
add_executable(media_packet_test media_packet_test.cpp)
target_link_libraries(media_packet_test PRIVATE playfast::core)
target_include_directories(media_packet_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME media_packet_test COMMAND media_packet_test)

# M2 第 5 步：设备身份持久化、SPAKE2、硬件能力协商与 ngtcp2 QUIC 控制面单元测试。
add_executable(quic_control_test quic_control_test.cpp)
target_link_libraries(quic_control_test PRIVATE playfast::core)
target_include_directories(quic_control_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME quic_control_test COMMAND quic_control_test)

# M2 第 6 步：媒体面 AES-256-GCM 认证加密与防重放滑动窗口单元测试。
add_executable(media_crypto_test media_crypto_test.cpp)
target_link_libraries(media_crypto_test PRIVATE playfast::core)
target_include_directories(media_crypto_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME media_crypto_test COMMAND media_crypto_test)

# M2 第 7 步：输入通道（冗余未确认事件、乱序去重、尾部补发、加密模拟与双端 UDP 端到端）测试。
add_executable(input_channel_test input_channel_test.cpp)
target_link_libraries(input_channel_test PRIVATE playfast::core)
if(WIN32)
    target_link_libraries(input_channel_test PRIVATE d3d11)
endif()
target_include_directories(input_channel_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME input_channel_test COMMAND input_channel_test)

# M3 第 2 步：低延迟 Opus 音频通道（编码/解码保真、1-frame 冗余恢复、PLC 淡出、防漂移裁剪、AEAD 加密与 WASAPI 烟雾）。
add_executable(audio_channel_test audio_channel_test.cpp)
target_link_libraries(audio_channel_test PRIVATE playfast::core)
if(WIN32)
    target_link_libraries(audio_channel_test PRIVATE d3d11)
endif()
target_include_directories(audio_channel_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME audio_channel_test COMMAND audio_channel_test)

# M3 第 3 步：光标形状归一化/RLE/LRU/20-bit QUIC 下发 + 被控端 5 秒本地键鼠防争抢仲裁与 Raw Input 过滤测试。
add_executable(cursor_and_arbiter_test cursor_and_arbiter_test.cpp)
target_link_libraries(cursor_and_arbiter_test PRIVATE playfast::core)
target_include_directories(cursor_and_arbiter_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME cursor_and_arbiter_test COMMAND cursor_and_arbiter_test)

# M3 第 4 步：双向文本剪贴板协议/防回声/QUIC 大块传输 + 多显示器协议/本机热切换测试。
add_executable(clipboard_and_display_test clipboard_and_display_test.cpp)
target_link_libraries(clipboard_and_display_test PRIVATE playfast::core)
if(WIN32)
    target_link_libraries(clipboard_and_display_test PRIVATE d3d11)
endif()
target_include_directories(clipboard_and_display_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME clipboard_and_display_test COMMAND clipboard_and_display_test)

# M3 第 5 步：Windows 服务配置原子读写、Named Pipe IPC 通道与真实 Worker 进程端到端测试。
if(WIN32 AND PLAYFAST_BUILD_SERVICE)
    add_executable(service_ipc_test service_ipc_test.cpp)
    target_link_libraries(service_ipc_test PRIVATE playfast_service_ipc)
    add_dependencies(service_ipc_test playfast)
    add_test(NAME service_ipc_test COMMAND service_ipc_test)
    set_tests_properties(service_ipc_test PROPERTIES TIMEOUT 60)
endif()

# 真的采集、硬编、硬解一遍。没有硬件编解码器的机器（CI、虚拟机）上会跳过而不是失败。
if(WIN32 AND PLAYFAST_BUILD_TOOLS)
    add_executable(loopback_smoke loopback_smoke.cpp)
    target_link_libraries(loopback_smoke PRIVATE playfast::core playfast_ticker d3d11 dxgi)

    add_test(NAME loopback_smoke COMMAND loopback_smoke --seconds 3)
    set_tests_properties(loopback_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

# 参考帧失效的编解码一致性测试：真硬编 + 重组 + 双硬解，逐像素核对 Y/UV 和编码器契约。
if(WIN32)
    add_executable(reference_invalidation_test reference_invalidation_test.cpp)
    target_link_libraries(reference_invalidation_test PRIVATE playfast::core d3d11 dxgi)
    target_include_directories(reference_invalidation_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)

    add_test(NAME reference_invalidation_test COMMAND reference_invalidation_test)
    set_tests_properties(reference_invalidation_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

    # M4 硬件编码/解码与全显存 4:4:4 端到端管线测试（不依赖桌面解锁，直接在 GPU 显存纹理上测全链路与亚像素色度精度）。
    add_executable(m4_gpu_pipeline_test
        m4_gpu_pipeline_test.cpp
        ${PROJECT_BINARY_DIR}/desktop/session/shaders/nv12_vs.h
        ${PROJECT_BINARY_DIR}/desktop/session/shaders/nv12_ps.h
        ${PROJECT_BINARY_DIR}/desktop/session/shaders/yuv444_ps.h
        ${PROJECT_BINARY_DIR}/desktop/session/shaders/ayuv_ps.h
    )
    target_link_libraries(m4_gpu_pipeline_test PRIVATE playfast::core d3d11 dxgi)
    target_include_directories(m4_gpu_pipeline_test PRIVATE
        ${PROJECT_SOURCE_DIR}/core/src
        ${PROJECT_BINARY_DIR}/desktop/session/shaders
    )
    add_dependencies(m4_gpu_pipeline_test playfast_session)

    add_test(NAME m4_gpu_pipeline_test COMMAND m4_gpu_pipeline_test)
    set_tests_properties(m4_gpu_pipeline_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()

# M5 第 1 步：RFC 9443 信令/打洞/4 字节中继协议、防探测黑洞密钥鉴权与 RelaySlotTable 单元测试。
if(PLAYFAST_BUILD_SERVER)
    add_executable(wan_protocol_test wan_protocol_test.cpp)
    target_link_libraries(wan_protocol_test PRIVATE playfast::core playfast_server_lib)
    target_include_directories(wan_protocol_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
    add_test(NAME wan_protocol_test COMMAND wan_protocol_test)

    add_executable(server_auth_admin_test server_auth_admin_test.cpp)
    target_link_libraries(server_auth_admin_test PRIVATE playfast::core playfast::https_client playfast_server_lib)
    target_include_directories(server_auth_admin_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
    add_test(NAME server_auth_admin_test COMMAND server_auth_admin_test)
    set_tests_properties(server_auth_admin_test PROPERTIES TIMEOUT 90)
endif()

# M5 第 2 步：零 IDR 码率自适应控制算法 + 真实 GPU 硬件编码器无 IDR 动态切码率测试。
add_executable(abr_controller_test abr_controller_test.cpp)
target_link_libraries(abr_controller_test PRIVATE playfast::core)
if(WIN32)
    target_link_libraries(abr_controller_test PRIVATE d3d11 dxgi)
endif()
target_include_directories(abr_controller_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
add_test(NAME abr_controller_test COMMAND abr_controller_test)
set_tests_properties(abr_controller_test PROPERTIES TIMEOUT 120)

# M5 第 3 步：单端口 playfast-server + pf_host + pf_session 全链路 E2E（自定义端口、黑洞防扫描、P2P 直连、4B 中继关 NACK、Relay->P2P 热升级、--reset-key）。
if(WIN32 AND PLAYFAST_BUILD_SERVER)
    add_executable(wan_e2e_test wan_e2e_test.cpp)
    target_link_libraries(wan_e2e_test PRIVATE playfast::core playfast_server_lib d3d11 dxgi)
    target_include_directories(wan_e2e_test PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
    add_test(NAME wan_e2e_test COMMAND wan_e2e_test)
    set_tests_properties(wan_e2e_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
endif()
