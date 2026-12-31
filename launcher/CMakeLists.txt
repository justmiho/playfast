# playfast：跨平台统一单入口可执行文件（Windows: playfast.exe / Linux: playfast / macOS: Playfast.app）。
#
# 设计约束：
#   - 启动器本身不静态链接 Qt、SDL 或 FFmpeg，体积仅几十 KB，启动极快；
#   - 按子命令动态加载对应角色模块（LoadLibraryW / dlopen）：
#       playfast                -> playfast_ui      （Qt Quick 主界面，默认自动托管本地 host）
#       playfast host ...       -> playfast_host    （纯 core 被控端，零 Qt/SDL 开销）
#       playfast session ...    -> playfast_session （SDL3 + 硬件渲染控制会话，零 Qt 开销）
#       playfast service ...    -> playfast_service （Windows SYSTEM 系统服务 / 跨 Session Worker，零 Qt/SDL）

add_executable(playfast
    main.cpp
    $<$<BOOL:${WIN32}>:playfast.rc>
)
target_compile_definitions(playfast PRIVATE PF_VERSION_STRING="${PROJECT_VERSION}")

if(WIN32)
    target_link_libraries(playfast PRIVATE shell32 user32 advapi32)
    set_target_properties(playfast PROPERTIES WIN32_EXECUTABLE ON)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(playfast PRIVATE ${CMAKE_DL_LIBS})
endif()

foreach(_role_target playfast_host playfast_session playfast_ui playfast_service playfast_service_worker)
    if(TARGET ${_role_target})
        add_dependencies(playfast ${_role_target})
    endif()
endforeach()
