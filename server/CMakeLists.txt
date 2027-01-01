# playfast-server：独立跨平台信令 + 高并发 4 字节裸 UDP 中继 + TLS 1.3 账密与内嵌 Web 管理后台服务器。
# 零 GUI、零 Qt/SDL、零 FFmpeg/D3D11 依赖，仅依赖 OpenSSL (SSL + Crypto) 与操作系统原生网络接口。

option(PLAYFAST_SERVER_STATIC "Build playfast-server as a fully static Linux musl executable" OFF)
if(PLAYFAST_SERVER_STATIC AND NOT WIN32)
    set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()

find_package(OpenSSL REQUIRED)

add_library(playfast_server_lib STATIC
    admin_ui_html.h
    auth_store.cpp
    auth_store.h
    http_admin_server.cpp
    http_admin_server.h
    relay_worker.cpp
    relay_worker.h
    server_instance.cpp
    server_instance.h
    server_key.cpp
    server_key.h
    signaling_service.cpp
    signaling_service.h
    smtp_mailer.cpp
    smtp_mailer.h
    spsc_ring.h
)
target_compile_definitions(playfast_server_lib PRIVATE PF_VERSION_STRING="${PROJECT_VERSION}")

if(WIN32)
    target_sources(playfast_server_lib PRIVATE io_win_rio.cpp)
    target_link_libraries(playfast_server_lib PUBLIC playfast::wan_proto OpenSSL::SSL OpenSSL::Crypto ws2_32 advapi32 crypt32)
else()
    target_sources(playfast_server_lib PRIVATE io_linux_mmsg.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(playfast_server_lib PUBLIC playfast::wan_proto OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
endif()

target_include_directories(playfast_server_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(playfast-server main.cpp)
target_compile_definitions(playfast-server PRIVATE PF_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(playfast-server PRIVATE playfast_server_lib)
if(PLAYFAST_SERVER_STATIC AND NOT WIN32)
    target_link_options(playfast-server PRIVATE -static -Wl,--gc-sections)
endif()
