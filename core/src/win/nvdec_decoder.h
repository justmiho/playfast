// NVIDIA NVDEC 硬件 4:4:4 视频解码器（HEVC RExt 4:4:4 8-bit）：
//   - 运行时从 System32 动态加载 nvcuda.dll + nvcuvid.dll，零额外随包 DLL；
//   - 通过 CUDA-D3D11 图形资源互操作把硬解出的 YUV444 三平面在 GPU 显存内直接拷入
//     pf_session_config.d3d11_device 上的 DXGI_FORMAT_R8_UNORM（ArraySize = 3）纹理数组，不经过 CPU 内存。
#pragma once

#include "../decoder.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 NVIDIA D3D11 设备上可用的 NVDEC 4:4:4 硬解能力位掩码（如 kCodecBitHevc_444），同时验证 CUDA-D3D11 纹理互操作可用。
uint32_t probe_nvdec_decoder_444_codecs(ComPtr<ID3D11Device> device);

// 创建 NVIDIA NVDEC 4:4:4 硬件解码器；硬件不支持时返回 nullptr 且 unsupported = true。
std::unique_ptr<VideoDecoder> create_nvdec_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                   uint32_t reference_window, bool &unsupported, std::string &error);

} // namespace pf::win
