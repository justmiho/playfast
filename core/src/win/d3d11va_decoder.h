// 硬件解码：libavcodec + D3D11VA。只接受硬件像素格式，硬解不可用就失败，绝不退回软解。
#pragma once

#include "playfast/core.h"

#include "../decoder.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace pf::win {

// 探测当前 D3D11 设备 + libavcodec 同时支持的 D3D11VA 硬解能力位掩码（pf::net::kCodecBit*）。
// 绝不包含软解。
uint32_t probe_d3d11_decoder_codecs(ComPtr<ID3D11Device> device);

using pf::DecodedFrame;

class D3D11vaDecoder final : public pf::VideoDecoder {
public:
    // device 是上屏用的设备；解出来的纹理带 SHADER_RESOURCE，可以直接采样。
    // reference_window：编码端会回头参考最近多少帧（帧信息里带着）。帧池按它留够，见 .cpp 里的说明。
    static std::unique_ptr<D3D11vaDecoder> create(ComPtr<ID3D11Device> device, pf_codec codec,
                                                  uint32_t reference_window, bool &unsupported, std::string &error);
    ~D3D11vaDecoder() override;

    // data 是一个完整的访问单元（Annex B）。got_frame 为 false 表示这次没有输出。
    bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                std::string &error) override;

    uint32_t reference_window() const override { return reference_window_; }
    pf_codec codec() const override { return codec_; }
    bool chroma_444() const override { return false; }
    const char *name() const override { return "D3D11VA"; }

    // 仅供 .cpp 里的 FFmpeg 回调调用，只在解码线程上触发。
    void note_missing_reference() { ++missing_references_; }
    bool reserve_dummy_frames(AVBufferRef *frames_ref, int count, std::string &error);
    void clear_dummy_frames();
    bool try_acquire_dummy_buffer(AVCodecContext *context, AVFrame *frame);

private:
    D3D11vaDecoder() = default;

    pf_codec codec_ = PF_CODEC_H264;
    uint32_t reference_window_ = 1;
    uint64_t missing_references_ = 0;
    uint32_t ref_allocs_in_packet_ = 0;
    AVBufferRef *device_ref_ = nullptr;
    AVCodecContext *context_ = nullptr;
    AVPacket *packet_ = nullptr;
    AVFrame *decoding_ = nullptr; // 接收用
    AVFrame *current_ = nullptr;  // 交给调用方的那一帧，攥着它的引用
    // HEVC 参考帧失效时的专用占位表面：这些切片在池子建好后立刻攥在手里，永远不作为解码目标写入，
    // 只在 FFmpeg 为缺失参考帧造占位（generate_missing_ref）时借出引用，详见 .cpp 里的说明。
    std::vector<AVFrame *> dummy_frames_;
};

} // namespace pf::win
