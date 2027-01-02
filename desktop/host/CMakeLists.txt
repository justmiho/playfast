# playfast_host：被控端角色模块（动态加载），由统一的 playfast 启动器按子命令 `playfast host ...` 拉起。
# 约束：只依赖 playfast core，不链接 Qt 和 SDL，跨平台纯 C++20。

add_library(playfast_host SHARED main.cpp)
target_link_libraries(playfast_host PRIVATE playfast::host_core playfast::builtin_server)
if(MSVC)
    target_link_libraries(playfast_host PRIVATE delayimp)
    target_link_options(playfast_host PRIVATE
        $<$<CONFIG:Debug>:/DELAYLOAD:libvpld.dll>
        $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:libvpl.dll>
    )
endif()
target_compile_definitions(playfast_host PRIVATE PF_HOST_BUILDING)
set_target_properties(playfast_host PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
