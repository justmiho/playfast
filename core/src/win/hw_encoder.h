// 跨厂商硬件视频编码器统一探测与创建分发：
//   - Intel (0x8086)  -> Intel VPL (Quick Sync)
//   - NVIDIA (0x10de) -> NVIDIA NVENC
//   - AMD (0x1002)    -> AMD AMF
// 严格只走显卡硬件编码器，无可用硬件编码器时返回 0 / nullptr（unsupported = true），绝不退回软编。
#pragma once

#include "../encoder.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pf::win {

enum class HwEncoderBackend {
    auto_select = 0,
    vpl = 1,
    nvenc = 2,
    amf = 3,
};

// 查询 D3D11 设备所属显卡适配器 VendorId（失败返回 0）。
uint32_t get_d3d11_device_vendor_id(ID3D11Device *device, std::string *adapter_name = nullptr);

// 探测当前 D3D11 设备在给定分辨率下实际可用的硬件编码能力位掩码（含 4:2:0 与 4:4:4 位）。
uint32_t probe_hw_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height,
                                 HwEncoderBackend backend = HwEncoderBackend::auto_select);

// 按设备所属显卡厂商（或显式指定的 backend）创建硬件编码器。
std::unique_ptr<VideoEncoder> create_hw_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                bool &unsupported, std::string &error,
                                                HwEncoderBackend backend = HwEncoderBackend::auto_select);

} // namespace pf::win
