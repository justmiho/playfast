// 跨厂商硬件视频解码器统一探测与创建分发：
//   - 4:2:0：AMD H.264 走 AMF 原生硬解（规避 AMD D3D11VA H.264 在 RFI 跳帧后触发误隐藏冻帧），
//            AMD HEVC/AV1（规避 AMF HEVC 1.4.26 LTR 解码第 17 帧花屏）及 Intel / NVIDIA 走 D3D11VA（libavcodec + D3D11VA）
//   - 4:4:4：NVIDIA 走 NVDEC（CUDA-D3D11 纹理数组互操作），Intel 走 oneVPL 硬解（D3D11 AYUV 纹理）
// 绝不退回任何软件解码。
#pragma once

#include "../decoder.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 D3D11 设备上可用的硬件解码能力位掩码。
// probe_444 为 false 时跳过 NVDEC CUDA / oneVPL 4:4:4 探测，避免纯 4:2:0 会话拉入 nvcuda / libmfx-gen 运行时。
uint32_t probe_hw_decoder_codecs(ComPtr<ID3D11Device> device, bool probe_444 = true);

// 按协商出的 codec 与 chroma_444 创建硬件解码器。
std::unique_ptr<VideoDecoder> create_hw_decoder(ComPtr<ID3D11Device> device, pf_codec codec, bool chroma_444,
                                                uint32_t reference_window, bool &unsupported, std::string &error);

} // namespace pf::win
