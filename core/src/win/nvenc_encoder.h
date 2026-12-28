// NVIDIA NVENC 硬件编码器（H.264 / HEVC / AV1，支持 4:2:0 NV12 与 4:4:4 AYUV D3D11 显存零拷贝输入、参考帧失效）。
// 运行时从 System32 动态加载显卡驱动自带的 nvEncodeAPI64.dll，无需随包附带私有 DLL；不可用时绝不退回软编。
#pragma once

#include "../encoder.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 NVIDIA 显卡在给定分辨率下实际可用的硬件编码能力位掩码（含 4:2:0 与 4:4:4 位）。
// 无可用硬件编码器时返回 0。
uint32_t probe_nvenc_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height);

// 在给定 NVIDIA D3D11 设备上创建硬件编码器；不支持所请求的 codec / 色度 / 分辨率时返回 nullptr 且 unsupported = true。
std::unique_ptr<VideoEncoder> create_nvenc_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                   bool &unsupported, std::string &error);

} // namespace pf::win
