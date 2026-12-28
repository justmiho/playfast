# playfast-server：独立跨平台信令 + 高并发 4 字节裸 UDP 中继服务器。
# 零 GUI、零 Qt/SDL、零 FFmpeg/D3D11 依赖，仅依赖 OpenSSL::Crypto 与操作系统原生批量 UDP 接口。

add_library(playfast_server_lib STATIC
    relay_worker.cpp
    relay_worker.h
    server_instance.cpp
    server_instance.h
    server_key.cpp
    server_key.h
    signaling_service.cpp
    signaling_service.h
    spsc_ring.h
)

if(WIN32)
    target_sources(playfast_server_lib PRIVATE io_win_rio.cpp)
    target_link_libraries(playfast_server_lib PUBLIC playfast::wan_proto ws2_32 advapi32)
else()
    target_sources(playfast_server_lib PRIVATE io_linux_mmsg.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(playfast_server_lib PUBLIC playfast::wan_proto Threads::Threads)
endif()

target_include_directories(playfast_server_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(playfast-server main.cpp)
target_compile_definitions(playfast-server PRIVATE PF_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(playfast-server PRIVATE playfast_server_lib)
