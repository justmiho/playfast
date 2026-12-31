cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(playfast_agent_tunnel LANGUAGES CXX)
    option(PLAYFAST_BUILD_TESTS "Build tunnel tests" ON)
    enable_testing()
endif()

add_library(playfast_agent STATIC agent_tunnel.cpp agent_tunnel.h)
add_library(playfast::agent ALIAS playfast_agent)
target_compile_features(playfast_agent PUBLIC cxx_std_20)
target_include_directories(playfast_agent PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(WIN32)
    target_sources(playfast_agent PRIVATE miniskydive_host_win.cpp miniskydive_host_win.h)
    target_compile_definitions(playfast_agent PUBLIC PF_HAS_MINISKYDIVE_HOST=1)
    target_link_libraries(playfast_agent PRIVATE advapi32 user32 userenv wtsapi32)
endif()

if(PLAYFAST_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tests/agent_tunnel_test.cpp")
    add_executable(agent_tunnel_test ../tests/agent_tunnel_test.cpp)
    target_link_libraries(agent_tunnel_test PRIVATE playfast::agent)
    add_test(NAME agent_tunnel_test COMMAND agent_tunnel_test)
endif()
