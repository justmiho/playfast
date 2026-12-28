# playfast-probe：枚举显卡适配器 / 输出，实测本机的硬件编解码能力（DXGI/D3D11VA + Intel VPL + NVIDIA NVENC/NVDEC + AMD AMF）。
# 只是开发和排障用的命令行工具，不随产品发布。目前只有 Windows 实现。

find_package(VPL CONFIG REQUIRED)
find_path(FFNVCODEC_INCLUDE_DIR NAMES ffnvcodec/nvEncodeAPI.h REQUIRED)
find_path(AMF_INCLUDE_DIR NAMES AMF/core/Factory.h REQUIRED)

add_executable(playfast-probe main.cpp)
target_include_directories(playfast-probe PRIVATE "${FFNVCODEC_INCLUDE_DIR}" "${AMF_INCLUDE_DIR}")
target_link_libraries(playfast-probe PRIVATE VPL::dispatcher d3d11 dxgi dxguid ole32)
target_compile_definitions(playfast-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
