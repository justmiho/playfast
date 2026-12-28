# playfast-refprobe：实测这台机器的 Intel 硬件编码器听不听参考帧控制（参考帧失效 / 长期参考帧）。
# 开发和排障用的命令行工具，不随产品发布。目前只有 Windows 实现。
#
# 编码直接用 VPL（要试各种参数组合），解码用 core 里的那个解码器，所以要能看到 core/src。

find_package(VPL CONFIG REQUIRED)

add_executable(playfast-refprobe main.cpp)
target_link_libraries(playfast-refprobe PRIVATE playfast::core VPL::dispatcher d3d11 dxgi)
target_include_directories(playfast-refprobe PRIVATE ${PROJECT_SOURCE_DIR}/core/src)
