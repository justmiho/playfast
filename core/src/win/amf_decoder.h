// AMD AMF（UVD / VCN）原生硬件视频解码器（H.264 / HEVC / AV1，D3D11 NV12 显存零拷贝输出）。
// 运行时从 System32 动态加载 AMD 驱动自带的 amfrt64.dll；规避 AMD D3D11VA H.264 驱动在参考帧失效（frame_num 跳变）后
// 触发误隐藏冻帧的固件缺陷，并严格保证 100% 硬件加速（绝不退回任何软件解码）。
#pragma once

#include "../decoder.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

// 探测当前 AMD D3D11 设备上可用的 AMF 原生硬件解码能力位掩码（仅含 4:2:0 位：H.264 / HEVC / AV1）。
uint32_t probe_amf_decoder_codecs(ComPtr<ID3D11Device> device);

// 在给定 AMD D3D11 设备上创建 AMF 原生硬件解码器（输出 PF_FRAME_FORMAT_D3D11_NV12）。
// out_dll_missing 非空时，若因 System32 下不存在 amfrt64.dll 而失败则置为 true。
std::unique_ptr<VideoDecoder> create_amf_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                 uint32_t reference_window, bool &unsupported, std::string &error,
                                                 bool *out_dll_missing = nullptr);

} // namespace pf::win
