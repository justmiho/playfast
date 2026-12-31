// 统一的硬件视频解码器接口。
//   - 4:2:0：AMD H.264 走 AmfDecoder（UVD/VCN 原生硬解，规避 AMD D3D11VA H.264 在 RFI 跳帧后的冻帧缺陷）；
//            AMD HEVC/AV1 与 Intel / NVIDIA 全部 4:2:0 走 D3D11vaDecoder（libavcodec + D3D11VA，规避 AMF HEVC 1.4.26 LTR 解码缺陷）
//   - 4:4:4：NVIDIA 走 NvdecDecoder（CUDA-D3D11 互操作，输出 R8x3 YUV444 纹理数组）
//            Intel 走 VplDecoder（Intel Quick Sync VPL 硬解，输出 AYUV 纹理）
// 严格遵守产品基调：只使用 GPU 硬件解码、画面全程留在显存里，绝不退回软件解码。
#pragma once

#include "playfast/core.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace pf {

struct DecodedFrame {
    // 平台显存句柄（Windows 下为 ID3D11Texture2D*，Android 直出 Surface 时为 nullptr）。
    // 归解码器所有，在下一次 decode() 产出新帧或解码器销毁前有效。
    void *texture = nullptr;
    uint32_t array_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int64_t tag = 0; // decode() 传入的帧标记
    pf_frame_format format = PF_FRAME_FORMAT_D3D11_NV12;
};

class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;

    // data 是一个完整的访问单元（H.264/HEVC 为 Annex B，AV1 为 OBU 流）。got_frame 为 false 表示本次未产出帧。
    virtual bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                        std::string &error) = 0;

    // 运行期原地换绑渲染输出表面（例如 Android AMediaCodec_setOutputSurface）。不支持时返回 false。
    virtual bool set_native_window(void *native_window, std::string &error)
    {
        (void)native_window;
        error = "in-place window rebind unsupported";
        return false;
    }

    virtual uint32_t reference_window() const = 0;
    virtual pf_codec codec() const = 0;
    virtual bool chroma_444() const { return false; }
    virtual const char *name() const = 0;
};

} // namespace pf
