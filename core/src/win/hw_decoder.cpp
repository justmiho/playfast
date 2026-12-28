#include "hw_decoder.h"

#include "../net/control_protocol.h"
#include "amf_decoder.h"
#include "d3d11va_decoder.h"
#include "hw_encoder.h"
#include "nvdec_decoder.h"
#include "vpl_decoder.h"

namespace pf::win {

uint32_t probe_hw_decoder_codecs(ComPtr<ID3D11Device> device, bool probe_444)
{
    if (!device) {
        return 0;
    }

    const uint32_t vendor = get_d3d11_device_vendor_id(device.Get());
    if (vendor == 0x1002) {
        // AMD 4:2:0：H.264 走 AMF 原生硬解（无 amfrt64.dll 时兜底 D3D11VA），HEVC / AV1 优先走 D3D11VA（兜底 AMF）。
        const uint32_t d3d_mask = probe_d3d11_decoder_codecs(device);
        const uint32_t amf_mask = probe_amf_decoder_codecs(device);
        if (amf_mask != 0) {
            return (d3d_mask & ~net::kCodecBitH264) | (amf_mask & net::kCodecBitH264)
                | (amf_mask & ~net::kCodecBitH264 & ~d3d_mask);
        }
        return d3d_mask;
    }

    uint32_t mask = probe_d3d11_decoder_codecs(device);
    if (mask == 0 || !probe_444) {
        return mask;
    }

    if (vendor == 0x10de) {
        mask |= probe_nvdec_decoder_444_codecs(device);
    } else if (vendor == 0x8086) {
        mask |= probe_vpl_decoder_444_codecs(device);
    } else {
        mask |= probe_nvdec_decoder_444_codecs(device);
        mask |= probe_vpl_decoder_444_codecs(device);
    }
    return mask;
}

std::unique_ptr<VideoDecoder> create_hw_decoder(ComPtr<ID3D11Device> device, pf_codec codec, bool chroma_444,
                                                uint32_t reference_window, bool &unsupported, std::string &error)
{
    unsupported = false;
    if (!device) {
        error = "D3D11 device is null";
        return nullptr;
    }

    std::string adapter_name;
    const uint32_t vendor = get_d3d11_device_vendor_id(device.Get(), &adapter_name);

    if (!chroma_444) {
        if (vendor == 0x1002) {
            if (codec == PF_CODEC_H264) {
                // AMD D3D11VA H.264 驱动在收到参考帧失效（frame_num 跳变，NonExistingFrameFlags != 0）后会触发误隐藏冻帧；
                // 原生 AMF UVD/VCN H.264 硬解无此缺陷且同为零拷贝 NV12 显存输出。
                bool dll_missing = false;
                if (auto dec = create_amf_decoder(device, codec, reference_window, unsupported, error, &dll_missing)) {
                    return dec;
                }
                if (!dll_missing) {
                    return nullptr;
                }
                return D3D11vaDecoder::create(std::move(device), codec, reference_window, unsupported, error);
            }
            // AMD HEVC / AV1：AMF HEVC 1.4.26 运行时在启用多槽 LTR 码流时第 17 帧会出现内部 RPS 异常，
            // 而 D3D11vaDecoder（含 get_buffer2 占位帧隔离）在 AMD HEVC 上全程逐字节稳定硬解；D3D11VA 不可用时再兜底 AMF。
            if (auto dec = D3D11vaDecoder::create(device, codec, reference_window, unsupported, error)) {
                return dec;
            }
            return create_amf_decoder(std::move(device), codec, reference_window, unsupported, error);
        }
        return D3D11vaDecoder::create(std::move(device), codec, reference_window, unsupported, error);
    }

    if (vendor == 0x10de) {
        return create_nvdec_decoder(std::move(device), codec, reference_window, unsupported, error);
    }
    if (vendor == 0x8086) {
        return create_vpl_decoder(std::move(device), codec, reference_window, unsupported, error);
    }
    if (vendor == 0x1002) {
        unsupported = true;
        error = "AMD GPU hardware video decoder does not support YUV 4:4:4 (refusing software decode)";
        return nullptr;
    }

    if (auto dec = create_nvdec_decoder(device, codec, reference_window, unsupported, error)) {
        return dec;
    }
    if (auto dec = create_vpl_decoder(device, codec, reference_window, unsupported, error)) {
        return dec;
    }
    unsupported = true;
    error = "no hardware 4:4:4 video decoder available on adapter '" + adapter_name + "'";
    return nullptr;
}

} // namespace pf::win
