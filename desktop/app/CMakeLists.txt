# playfast_ui：Qt Quick 主界面角色模块（动态加载），由统一的 playfast 启动器无参数启动。
# 职责：
#   - 展示本机身份、局域网地址与可被控状态，并自动托管本地 `playfast host` 子进程；
#   - 管理控制端连接，每个远程会话启动一个独立的 `playfast session` 子进程。
#
# 许可证提醒：Qt 走 LGPL，只能动态链接；新增 Qt 模块之前先确认它不是 GPL-only（Quick / QuickControls2 均为 LGPL）。

if(WIN32)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Quick QuickControls2)
else()
    find_package(Qt6 6.8 REQUIRED COMPONENTS Network Quick QuickControls2)
endif()

qt_standard_project_setup(REQUIRES 6.8)

add_library(playfast_ui SHARED
    main.cpp
    $<$<BOOL:${WIN32}>:playfast_ui.rc>
)

qt_add_resources(playfast_ui "playfast_icons"
    PREFIX "/icons"
    BASE "${CMAKE_SOURCE_DIR}/assets"
    FILES
        "${CMAKE_SOURCE_DIR}/assets/ios_icon_1024.png"
)

qt_add_qml_module(playfast_ui
    URI Playfast
    VERSION 1.0
    NO_PLUGIN
    NO_CACHEGEN
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Playfast
    QML_FILES
        Theme.qml
        PfWallpaper.qml
        PfGlass.qml
        PfBrandMark.qml
        PfDot.qml
        PfSpinner.qml
        PfChip.qml
        PfButton.qml
        PfIconButton.qml
        PfTextField.qml
        PfSwitch.qml
        PfSegmented.qml
        PfOptionGroup.qml
        PfSlider.qml
        PfProgressBar.qml
        PfKbd.qml
        PfBanner.qml
        PfDialog.qml
        PfMenu.qml
        PfMenuItem.qml
        Main.qml
        CustomTitleBar.qml
        RemoteToolbar.qml
        SessionTabBar.qml
        HomePage.qml
        SettingsPage.qml
        ServerAuthDialog.qml
        AgentSettingsPanel.qml
        AgentFloatingWindow.qml
        AgentCaptionWindow.qml
        AgentOverlayWindow.qml
        AgentHistoryWindow.qml
        HomeIcon.qml
        AppTextContextMenu.qml
        AppToolTip.qml
        AppToolTipStyle.qml
        CloseRemoteDialog.qml
        ServiceGuideDialog.qml
    SOURCES
        AgentSettings.h
        AgentSettings.cpp
        AgentController.h
        AgentController.cpp
        LocalAgentBridge.h
        LocalAgentBridge.cpp
        DeviceHistory.h
        DeviceHistory.cpp
        PackageManager.h
        PackageManager.cpp
        SessionLauncher.h
        SessionLauncher.cpp
        TrayController.h
        TrayController.cpp
        WindowChromeController.h
        WindowChromeController.cpp
)

target_include_directories(playfast_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(playfast_ui PRIVATE Qt6::Quick Qt6::QuickControls2 playfast::identity playfast::https_client playfast::client_common playfast::builtin_server)
if(WIN32)
    if(PLAYFAST_BUILD_AGENT)
        target_compile_definitions(playfast_ui PRIVATE PF_AGENT_UI=1)
        if(TARGET playfast::agent)
            target_link_libraries(playfast_ui PRIVATE playfast::agent)
        endif()
    endif()
    if(PLAYFAST_BUILD_MICROPHONE)
        target_compile_definitions(playfast_ui PRIVATE PF_VOICE_UI=1)
    endif()
    if(TARGET playfast_service_ipc)
        target_link_libraries(playfast_ui PRIVATE playfast_service_ipc)
        target_compile_definitions(playfast_ui PRIVATE PF_HAS_WIN_SERVICE=1)
    endif()
    target_link_libraries(playfast_ui PRIVATE user32 gdi32 shell32 dwmapi comctl32 crypt32 advapi32 iphlpapi ws2_32 ole32 oleaut32 winhttp bcrypt winmm)
else()
    target_link_libraries(playfast_ui PRIVATE Qt6::Network)
endif()
target_compile_definitions(playfast_ui PRIVATE PF_UI_BUILDING)
set_target_properties(playfast_ui PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
