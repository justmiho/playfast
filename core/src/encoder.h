// 统一的硬件编码器接口。每家显卡一个实现：Intel VPL（已有）、NVENC、AMF（M4）。
// 目前接口直接用 D3D11 类型，只服务 Windows；做其他平台时再抽象纹理句柄。
#pragma once

#include "playfast/core.h"

#include "win/d3d11_util.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pf {

// 参考帧窗口最大能开到多少。HEVC 的 DPB 最多 16 帧（含正在解的那一帧）。
constexpr uint32_t kMaxReferenceWindow = 15;

struct EncoderConfig {
    pf_codec codec = PF_CODEC_HEVC;
    uint32_t width = 0; // 画面有效尺寸
    uint32_t height = 0;
    uint32_t fps_num = 60;
    uint32_t fps_den = 1;
    uint32_t bitrate_kbps = 20000;
    bool chroma_444 = false; // true = 硬件 YUV 4:4:4 无色度抽样；false = 默认 4:2:0
    // 参考帧窗口：编码器留着最近多少帧，供"参考帧失效"时回头去参考（见 FrameRequest::recover）。
    // 1 = 只留上一帧，对面丢了帧只能发关键帧。越大，对面的求救能晚到越久。
    //
    // 默认 12 帧，60 fps 下是 183 ms：从对面的"最新的好帧"编出来，到它的求救走到这里，不能超过这么久。
    // 8 帧（117 ms）只够"刚发现丢帧就求救"；对面等了 100 ms 重传没等到再求救时已经够不着，只能发关键帧
    // （开发机实测，见 docs/roadmap.md）。12 帧在往返 50 ms 以内的链路上够得着。
    // 代价只有显存：解码端的帧池要 2W + 4 张纹理（d3d11va_decoder.cpp），编码耗时和码率不受影响（实测）。
    // 帧率更高时同样的帧数盖住的时间更短，到时候要跟着帧率调。
    //
    // 编码器不一定给得了这么多，实际生效的值看 VideoEncoder::reference_window()。
    uint32_t reference_window = 12;
};

// 这一帧怎么编。
struct FrameRequest {
    // 调用方给这一帧起的编号（帧序号）。之后的 last_good、EncodedFrame::base 都用它指帧。
    uint32_t id = 0;
    // 编成关键帧。
    bool keyframe = false;
    // 参考帧失效：对面手里最新的一帧好画面是 last_good，它之后的帧对面没有（或者解不了）。
    // 这一帧只准依赖 last_good 或者更早的、对面肯定有的帧；编码器手里已经没有这样的帧时，改发关键帧。
    bool recover = false;
    uint32_t last_good = 0;
};

struct EncodedFrame {
    std::vector<uint8_t> data; // 一个完整的访问单元（Annex B）。空 = 这次没有输出
    bool keyframe = false;
    // 这一帧是从哪一帧预测来的（调用方的编号）；关键帧时等于它自己的编号。
    // 每一帧只依赖这一帧：解码端解过它（并且那之后解码器没有被重置过）就解得了这一帧。
    uint32_t base = 0;
};

class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;

    // 取一张本帧要写入的显存纹理（4:2:0 为 NV12，4:4:4 为 input_format() 指定的 AYUV 或 BGRA）。
    // 纹理归编码器所有，可能比画面大（按 16 对齐），调用方把画面写进左上角，然后调 end_frame。
    virtual bool begin_frame(ID3D11Texture2D *&target, std::string &error) = 0;

    // 编码器期望的输入 D3D11 纹理像素格式（默认 DXGI_FORMAT_NV12；4:4:4 下为 DXGI_FORMAT_AYUV 等）。
    virtual DXGI_FORMAT input_format() const { return DXGI_FORMAT_NV12; }

    // 编码器 begin_frame() 返回的是否为固定复用的纹理池（false 表示临时分配的表面，VideoConverter 不得缓存其输出视图）。
    virtual bool has_fixed_input_pool() const { return true; }

    // 编码刚写好的那一帧，等它编完。低延迟配置下一帧进一帧出；
    // 万一编码器这次没吐数据，返回 true 且 out.data 为空（这一帧的编号可以留给下一帧用）。
    virtual bool end_frame(const FrameRequest &request, EncodedFrame &out, std::string &error) = 0;

    // 停动后零显存拷贝静态锐化补帧：复用编码器内部保留的上一帧已转换显存表面直接补编 1 帧低 QP P 帧。
    // 默认返回 false，由调用方按需回退到重新采集。
    virtual bool repeat_last_frame(const FrameRequest &request, EncodedFrame &out, std::string &error)
    {
        (void)request;
        (void)out;
        (void)error;
        return false;
    }

    // 实际的参考帧窗口：解码端最多要同时留着这么多帧。
    virtual uint32_t reference_window() const = 0;

    // 对面带着"最新的好帧"求救时（FrameRequest::recover），发不发得出恢复帧。false = 只能发关键帧：
    // 窗口是 1，或者这台机器的编码器不听参考帧控制。运行中可能从 true 变成 false（发现它不听话的那一刻）。
    virtual bool can_recover() const = 0;

    // 运行期动态调整目标码率（ABR 拥塞控制用，不重建编码器、不强发 IDR、不打断参考帧窗口）。
    // 返回 true 表示底层硬件编码器接受了本次在线更新。
    virtual bool set_bitrate_kbps(uint32_t bitrate_kbps)
    {
        (void)bitrate_kbps;
        return false;
    }

    virtual const char *name() const = 0;
};

} // namespace pf
