// Intel Quick Sync（oneVPL 2.x）硬件 4:4:4 视频解码器（HEVC RExt 4:4:4 8-bit -> D3D11 DXGI_FORMAT_AYUV 显存纹理）。
// 仅使用硬件加速实现（MFX_IMPL_TYPE_HARDWARE + D3D11），不可用时返回 unsupported = true，绝不退回软解。
#pragma once

#include "../decoder.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 Intel D3D11 设备上可用的 VPL 4:4:4 硬解能力位掩码（如 kCodecBitHevc_444）。
uint32_t probe_vpl_decoder_444_codecs(ComPtr<ID3D11Device> device);

// 创建 Intel VPL 4:4:4 硬件解码器；硬件不支持时返回 nullptr 且 unsupported = true。
std::unique_ptr<VideoDecoder> create_vpl_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                 uint32_t reference_window, bool &unsupported, std::string &error);

} // namespace pf::win
