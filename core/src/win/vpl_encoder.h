// Intel VPL（Quick Sync）编码器。输入是显存里的 NV12 纹理，不经过内存。
#pragma once

#include "../encoder.h"

#include <cstdint>
#include <memory>

namespace pf::win {

// 探测当前 Intel 显卡在给定分辨率下实际可用的硬件编码能力位掩码（pf::net::kCodecBit*）。
// 不退回软件实现；无可用硬件编码器时返回 0。
uint32_t probe_vpl_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height);

// device 要建在 Intel 显卡上，并且已经打开 multithread protection（VPL 会在自己的线程里用它）。
// 这台机器上没有可用的 Intel 硬件编码器时返回 nullptr，unsupported 置 true。
std::unique_ptr<VideoEncoder> create_vpl_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                 bool &unsupported, std::string &error);

} // namespace pf::win
