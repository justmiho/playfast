// AMD AMF（Advanced Media Framework）硬件编码器（H.264 / HEVC / AV1，D3D11 NV12 显存零拷贝输入）。
// 运行时从 System32 动态加载 AMD 显卡驱动自带的 amfrt64.dll；不支持 4:4:4 或无硬编时返回 unsupported = true，绝不退回软编。
#pragma once

#include "../encoder.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 AMD 显卡在给定分辨率下实际可用的硬件编码能力位掩码（AMF 仅支持 4:2:0，不含 4:4:4 位）。
// 无可用硬件编码器时返回 0。
uint32_t probe_amf_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height);

// 在给定 AMD D3D11 设备上创建硬件编码器；不支持所请求的 codec / 色度 / 分辨率时返回 nullptr 且 unsupported = true。
std::unique_ptr<VideoEncoder> create_amf_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                 bool &unsupported, std::string &error);

} // namespace pf::win
