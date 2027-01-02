# playfast_service：Windows SYSTEM 系统服务角色模块 + 轻量本地 Named Pipe IPC 库。
#
# - playfast_service_ipc（STATIC）：零 Qt/SDL/core 依赖，供 playfast_service、playfast_ui 和单元测试共享。
# - playfast_service（SHARED）：Session 0 SCM 守护（--run）与服务管理命令，零 core/OpenSSL/FFmpeg/D3D11 依赖。
# - playfast_service_worker（SHARED）：交互会话 SYSTEM Worker（--worker），仅链接 playfast::host_core（零 FFmpeg）。

add_library(playfast_service_ipc STATIC
    service_config.cpp
    service_config.h
    service_ipc.cpp
    service_ipc.h
)
target_include_directories(playfast_service_ipc PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/core/include
)
target_link_libraries(playfast_service_ipc PRIVATE advapi32 crypt32)

add_library(playfast_service SHARED main.cpp)
target_link_libraries(playfast_service PRIVATE playfast_service_ipc advapi32 wtsapi32 userenv ole32 oleaut32)
target_compile_definitions(playfast_service PRIVATE PF_SERVICE_BUILDING)
set_target_properties(playfast_service PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

add_library(playfast_service_worker SHARED worker.cpp)
target_link_libraries(playfast_service_worker PRIVATE playfast::host_core playfast::builtin_server playfast_service_ipc advapi32)
if(PLAYFAST_BUILD_AGENT AND TARGET playfast::agent)
    target_link_libraries(playfast_service_worker PRIVATE playfast::agent)
    target_compile_definitions(playfast_service_worker PRIVATE PF_SERVICE_LOCAL_AGENT=1)
endif()
if(MSVC)
    target_link_libraries(playfast_service_worker PRIVATE delayimp)
    target_link_options(playfast_service_worker PRIVATE
        $<$<CONFIG:Debug>:/DELAYLOAD:libvpld.dll>
        $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:libvpl.dll>
    )
endif()
target_compile_definitions(playfast_service_worker PRIVATE PF_SERVICE_WORKER_BUILDING)
set_target_properties(playfast_service_worker PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
