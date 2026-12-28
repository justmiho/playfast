#include "d3d11va_decoder.h"

#include "../log.h"
#include "../net/control_protocol.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
}

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace pf::win {

namespace {

// 渲染端会在解码器继续工作的同时攥着最近的一两帧，池子要多留几张。
constexpr int kExtraPoolFrames = 4;

// HEVC 参考帧失效时，需要单独攥在手里的占位切片数。
//
// 原因（已用 D3D11VA/DXVA2 提交拦截实证）：
// 1. 参考帧失效之后的恢复帧，HEVC 码流的 RPS（ST_FOLL）里仍然列着没收到的那几帧（used_by_curr_pic = 0），
//    等它们自己滑出窗口。FFmpeg 的 hevc/refs.c:generate_missing_ref() 会给每一张缺失帧从池子里拿一张占位纹理，
//    而 dxva2_hevc.c 会把所有带 SHORT_REF 标志的 DPB 项——包括占位帧——全部写进 DXVA_PicParams_HEVC::RefPicList[15]。
// 2. 如果占位帧是从共用池子里拿的，它大概率会复用到早先真实解码过、刚滑出窗口的旧表面。
//    在 Intel D3D11VA/DXVA2 驱动里，旧表面离开参考列表时它关联的 DMV（temporal MVP collocated MV）槽位已被回收
//    并分配给后来的真实帧，但旧表面本身的 DMV 索引记录没有清空；当 FFmpeg 把它作为占位重新塞进 RefPicList
//    与真实参考帧同批提交时，两张表面在驱动内别名冲突到同一块 DMV 缓冲区，导致恢复帧里依赖 TMVP 的运动块静默花屏
//    （FFmpeg 和 D3D11 全程零报错）。
// 3. 把最多 min(W, 15) 张切片在建好帧池后立刻取出来攥住，让它们永远不作为解码目标写入，并通过 get_buffer2
//    回调把单次 avcodec_send_packet() 里的第 2+ 次 AV_GET_BUFFER_FLAG_REF 分配（在 libavcodec/hevc 中唯一
//    来源就是 generate_missing_ref）定向到这些干净的占位切片，彻底隔离旧表面。
// 4. 同时，真实解码帧独占池子里剩下的至少 max(default + kExtraPoolFrames, W + 1 + kExtraPoolFrames) 张切片，
//    不再被占位帧挤爆（窗口 W=15 时总池深 26+15=41，远低于 DXVA_PicEntry_HEVC::Index7Bits 的 127 上限）。
// H.264 的缺失帧不另占纹理，也不走这条路径，返回 0。
constexpr int kMaxHevcRefPicList = 15;

int dummy_reference_count(pf_codec codec, uint32_t reference_window)
{
    if (codec != PF_CODEC_HEVC || reference_window <= 1) {
        return 0;
    }
    return std::min<int>(static_cast<int>(reference_window), kMaxHevcRefPicList);
}

std::string av_error_string(const char *what, int code)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return std::string(what) + ": " + text;
}

// 关键的一步：只接受 D3D11 硬件格式。
// 列表里没有它（这个 profile 硬解不了）就返回 NONE 让解码失败，而不是让 FFmpeg 挑一个软件格式悄悄软解。
AVPixelFormat get_format(AVCodecContext *context, const AVPixelFormat *formats)
{
    bool offered = false;
    for (const AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_D3D11) {
            offered = true;
            break;
        }
    }
    if (!offered) {
        log(PF_LOG_ERROR, "decoder: D3D11VA is not available for this stream; refusing software decode");
        return AV_PIX_FMT_NONE;
    }

    // 自己建帧池，为的是给纹理加上 SHADER_RESOURCE：这样解出来的纹理可以直接被着色器采样，不用再拷一次。
    AVBufferRef *frames_ref = nullptr;
    int result = avcodec_get_hw_frames_parameters(context, context->hw_device_ctx, AV_PIX_FMT_D3D11, &frames_ref);
    if (result < 0) {
        log(PF_LOG_ERROR, "decoder: %s", av_error_string("avcodec_get_hw_frames_parameters", result).c_str());
        return AV_PIX_FMT_NONE;
    }

    auto *frames = reinterpret_cast<AVHWFramesContext *>(frames_ref->data);
    auto *d3d11_frames = static_cast<AVD3D11VAFramesContext *>(frames->hwctx);
    d3d11_frames->BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    auto *self = static_cast<D3D11vaDecoder *>(context->opaque);
    const int dummy_count = dummy_reference_count(self->codec(), self->reference_window());
    // playfast 采用无 B 帧低延迟 P 帧码流，按实际参考窗口对齐池深而非被 FFmpeg 22 帧默认上限绑死：
    // AV1 协议固定有 8 个参考槽，下限保 8 + 1 + kExtraPoolFrames；H.264/HEVC 按 reference_window + 2 + kExtraPoolFrames（至少 8）。
    const int min_real = (self->codec() == PF_CODEC_AV1)
        ? (8 + 1 + kExtraPoolFrames)
        : 8;
    const int real_pool = std::max(static_cast<int>(self->reference_window()) + 2 + kExtraPoolFrames, min_real);
    frames->initial_pool_size = real_pool + dummy_count;

    // 分辨率或参数变化重新协商时，先释放旧占位帧与旧帧池再分配新 Texture2DArray，避免 2x 显存峰值。
    self->clear_dummy_frames();
    av_buffer_unref(&context->hw_frames_ctx);

    result = av_hwframe_ctx_init(frames_ref);
    if (result < 0) {
        log(PF_LOG_ERROR, "decoder: %s", av_error_string("av_hwframe_ctx_init", result).c_str());
        av_buffer_unref(&frames_ref);
        return AV_PIX_FMT_NONE;
    }

    if (dummy_count > 0) {
        std::string reserve_error;
        if (!self->reserve_dummy_frames(frames_ref, dummy_count, reserve_error)) {
            log(PF_LOG_ERROR, "decoder: %s", reserve_error.c_str());
            av_buffer_unref(&frames_ref);
            return AV_PIX_FMT_NONE;
        }
    }

    log(PF_LOG_INFO, "decoder: D3D11VA %s, coded %dx%d, pool of %d textures (%d reserved for missing refs)",
        avcodec_get_name(context->codec_id), frames->width, frames->height, frames->initial_pool_size, dummy_count);

    context->hw_frames_ctx = frames_ref;
    return AV_PIX_FMT_D3D11;
}

int get_buffer2(AVCodecContext *context, AVFrame *frame, int flags)
{
    auto *self = static_cast<D3D11vaDecoder *>(context->opaque);
    if (self != nullptr && context->hw_frames_ctx != nullptr && (flags & AV_GET_BUFFER_FLAG_REF) != 0) {
        if (self->try_acquire_dummy_buffer(context, frame)) {
            return 0;
        }
    }
    return avcodec_default_get_buffer2(context, frame, flags);
}

// 打这条日志的是不是我们的某个解码器。FFmpeg 把"打日志的那个对象"交给回调，它的第一个成员是 AVClass *。
// 日志回调是整个进程共用的，别人的 AVCodecContext 也会走到这里，所以要认 get_format 是不是我们设的那个。
D3D11vaDecoder *decoder_of(void *object)
{
    if (object == nullptr || *static_cast<const AVClass *const *>(object) != avcodec_get_class()) {
        return nullptr;
    }
    const auto *context = static_cast<const AVCodecContext *>(object);
    return context->get_format == get_format ? static_cast<D3D11vaDecoder *>(context->opaque) : nullptr;
}

// 参考帧失效之后的头几帧，码流里列出的参考帧仍然包括没收到的那几帧（见 min_pool_frames 的说明）。
// FFmpeg 的 HEVC 解码器对每一张都报一次这句话，一直报到它们滑出窗口：丢一次帧就是几十上百行 error。
// 这是预期之中的事：缺的那些帧没有哪一帧去用——交给解码器的帧，它依赖的那一帧一定交付过
// （net::FrameAssembler）。所以不逐条打，只数个数，解码器销毁时报一个总数。
// 窗口是 1 时不会有参考帧失效，这句话就是真出了事，照常打。
constexpr char kMissingReference[] = "Could not find ref with POC";

void av_log_to_pf(void *object, int level, const char *format, va_list args)
{
    if (level > AV_LOG_WARNING) {
        return;
    }
    char message[512];
    std::vsnprintf(message, sizeof(message), format, args);
    size_t length = std::strlen(message);
    while (length > 0 && (message[length - 1] == '\n' || message[length - 1] == '\r')) {
        message[--length] = '\0';
    }
    if (length == 0) {
        return;
    }
    if (std::strncmp(message, kMissingReference, sizeof(kMissingReference) - 1) == 0) {
        if (D3D11vaDecoder *decoder = decoder_of(object); decoder != nullptr && decoder->reference_window() > 1) {
            decoder->note_missing_reference();
            return;
        }
    }
    log(level <= AV_LOG_ERROR ? PF_LOG_ERROR : PF_LOG_WARNING, "ffmpeg: %s", message);
}

// DXVA / D3D11VA AV1 Main Profile 0 硬解 profile GUID（不依赖特定版本 Windows SDK 头文件宏）。
constexpr GUID kD3D11DecoderProfileAv1VldProfile0 = {
    0xb8be4ccb, 0xcf53, 0x46ba, {0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a}};

AVCodecID to_av_codec_id(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return AV_CODEC_ID_H264;
    case PF_CODEC_HEVC:
        return AV_CODEC_ID_HEVC;
    case PF_CODEC_AV1:
        return AV_CODEC_ID_AV1;
    }
    return AV_CODEC_ID_NONE;
}

bool libavcodec_has_d3d11va(AVCodecID codec_id, const AVCodec **out_codec = nullptr)
{
    const AVCodec *av_codec = avcodec_find_decoder(codec_id);
    if (av_codec == nullptr) {
        return false;
    }
    for (int i = 0;; ++i) {
        const AVCodecHWConfig *config = avcodec_get_hw_config(av_codec, i);
        if (config == nullptr) {
            break;
        }
        if (config->pix_fmt == AV_PIX_FMT_D3D11 && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0) {
            if (out_codec != nullptr) {
                *out_codec = av_codec;
            }
            return true;
        }
    }
    return false;
}

} // namespace

uint32_t probe_d3d11_decoder_codecs(ComPtr<ID3D11Device> device)
{
    if (!device) {
        return 0;
    }
    ComPtr<ID3D11VideoDevice> video_device;
    if (FAILED(device.As(&video_device)) || !video_device) {
        return 0;
    }

    uint32_t hw_mask = 0;
    const UINT profile_count = video_device->GetVideoDecoderProfileCount();
    for (UINT i = 0; i < profile_count; ++i) {
        GUID profile{};
        if (FAILED(video_device->GetVideoDecoderProfile(i, &profile))) {
            continue;
        }
        uint32_t bit = 0;
        if (IsEqualGUID(profile, D3D11_DECODER_PROFILE_H264_VLD_NOFGT)) {
            bit = net::kCodecBitH264;
        } else if (IsEqualGUID(profile, D3D11_DECODER_PROFILE_HEVC_VLD_MAIN)) {
            bit = net::kCodecBitHevc;
        } else if (IsEqualGUID(profile, kD3D11DecoderProfileAv1VldProfile0)) {
            bit = net::kCodecBitAv1;
        } else {
            continue;
        }
        BOOL supported = FALSE;
        if (SUCCEEDED(video_device->CheckVideoDecoderFormat(&profile, DXGI_FORMAT_NV12, &supported))
            && supported == TRUE) {
            hw_mask |= bit;
        }
    }

    uint32_t mask = 0;
    if ((hw_mask & net::kCodecBitH264) != 0 && libavcodec_has_d3d11va(AV_CODEC_ID_H264)) {
        mask |= net::kCodecBitH264;
    }
    if ((hw_mask & net::kCodecBitHevc) != 0 && libavcodec_has_d3d11va(AV_CODEC_ID_HEVC)) {
        mask |= net::kCodecBitHevc;
    }
    if ((hw_mask & net::kCodecBitAv1) != 0 && libavcodec_has_d3d11va(AV_CODEC_ID_AV1)) {
        mask |= net::kCodecBitAv1;
    }
    return mask;
}

std::unique_ptr<D3D11vaDecoder> D3D11vaDecoder::create(ComPtr<ID3D11Device> device, pf_codec codec,
                                                       uint32_t reference_window, bool &unsupported,
                                                       std::string &error)
{
    unsupported = false;
    av_log_set_callback(av_log_to_pf);

    std::unique_ptr<D3D11vaDecoder> self(new D3D11vaDecoder());
    self->codec_ = codec;
    self->reference_window_ = std::max<uint32_t>(reference_window, 1);

    const AVCodecID codec_id = to_av_codec_id(codec);
    if (codec_id == AV_CODEC_ID_NONE) {
        unsupported = true;
        error = "unknown video codec";
        return nullptr;
    }

    const AVCodec *av_codec = nullptr;
    if (!libavcodec_has_d3d11va(codec_id, &av_codec)) {
        unsupported = true;
        error = "libavcodec was built without D3D11VA support for this codec";
        return nullptr;
    }

    self->device_ref_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (self->device_ref_ == nullptr) {
        error = "av_hwdevice_ctx_alloc failed";
        return nullptr;
    }
    auto *device_context = reinterpret_cast<AVHWDeviceContext *>(self->device_ref_->data);
    auto *d3d11_device = static_cast<AVD3D11VADeviceContext *>(device_context->hwctx);
    d3d11_device->device = device.Get();
    d3d11_device->device->AddRef(); // FFmpeg 释放设备上下文时会 Release
    int result = av_hwdevice_ctx_init(self->device_ref_);
    if (result < 0) {
        error = av_error_string("av_hwdevice_ctx_init", result);
        return nullptr;
    }

    self->context_ = avcodec_alloc_context3(av_codec);
    self->packet_ = av_packet_alloc();
    self->decoding_ = av_frame_alloc();
    self->current_ = av_frame_alloc();
    if (self->context_ == nullptr || self->packet_ == nullptr || self->decoding_ == nullptr
        || self->current_ == nullptr) {
        error = "out of memory";
        return nullptr;
    }

    self->context_->hw_device_ctx = av_buffer_ref(self->device_ref_);
    self->context_->opaque = self.get(); // get_format / get_buffer2 要访问帧池与占位切片配置
    self->context_->get_format = get_format;
    if (dummy_reference_count(codec, self->reference_window_) > 0) {
        self->context_->get_buffer2 = get_buffer2;
    }
    self->context_->flags |= AV_CODEC_FLAG_LOW_DELAY; // 解一帧出一帧，不为了重排序攒帧
    self->context_->thread_count = 1;                 // 帧级多线程会引入整帧的延迟；硬解也用不上

    result = avcodec_open2(self->context_, av_codec, nullptr);
    if (result < 0) {
        error = av_error_string("avcodec_open2", result);
        return nullptr;
    }
    return self;
}

bool D3D11vaDecoder::reserve_dummy_frames(AVBufferRef *frames_ref, int count, std::string &error)
{
    dummy_frames_.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        AVFrame *frame = av_frame_alloc();
        if (frame == nullptr) {
            clear_dummy_frames();
            error = "out of memory allocating dummy reference frame";
            return false;
        }
        int result = av_hwframe_get_buffer(frames_ref, frame, 0);
        if (result < 0) {
            av_frame_free(&frame);
            clear_dummy_frames();
            error = av_error_string("av_hwframe_get_buffer (dummy ref)", result);
            return false;
        }
        dummy_frames_.push_back(frame);
    }
    return true;
}

void D3D11vaDecoder::clear_dummy_frames()
{
    for (AVFrame *frame : dummy_frames_) {
        av_frame_free(&frame);
    }
    dummy_frames_.clear();
}

bool D3D11vaDecoder::try_acquire_dummy_buffer(AVCodecContext *context, AVFrame *frame)
{
    // 单次 decode()（一个完整访问单元，thread_count = 1）内：
    // 第 1 次 AV_GET_BUFFER_FLAG_REF 分配必为当前解码帧（ff_hevc_set_new_ref），走默认真实表面池；
    // 第 2+ 次必为缺失参考帧占位（generate_missing_ref），借出从未解码写入过的专用占位切片。
    const uint32_t seq = ref_allocs_in_packet_++;
    if (seq == 0 || dummy_frames_.empty()) {
        return false;
    }

    for (AVFrame *dummy : dummy_frames_) {
        if (dummy == nullptr || dummy->buf[0] == nullptr || dummy->hw_frames_ctx == nullptr) {
            continue;
        }
        if (dummy->hw_frames_ctx->data != context->hw_frames_ctx->data) {
            continue;
        }
        // refcount == 1 说明只有我们自己的 dummy_frames_ 攥着它，当前 DPB 里没有别的缺失帧占用这张切片。
        if (av_buffer_get_ref_count(dummy->buf[0]) != 1) {
            continue;
        }
        AVBufferRef *hw_frames_ref = av_buffer_ref(context->hw_frames_ctx);
        AVBufferRef *buf_ref = av_buffer_ref(dummy->buf[0]);
        if (hw_frames_ref == nullptr || buf_ref == nullptr) {
            av_buffer_unref(&hw_frames_ref);
            av_buffer_unref(&buf_ref);
            return false;
        }
        frame->hw_frames_ctx = hw_frames_ref;
        frame->buf[0] = buf_ref;
        frame->data[0] = dummy->data[0];
        frame->data[1] = dummy->data[1];
        frame->format = AV_PIX_FMT_D3D11;
        frame->width = context->coded_width;
        frame->height = context->coded_height;
        frame->extended_data = frame->data;
        return true;
    }
    return false;
}

D3D11vaDecoder::~D3D11vaDecoder()
{
    av_frame_free(&current_);
    av_frame_free(&decoding_);
    av_packet_free(&packet_);
    avcodec_free_context(&context_);
    clear_dummy_frames();
    av_buffer_unref(&device_ref_);
    if (missing_references_ != 0) {
        log(PF_LOG_INFO,
            "decoder: the stream listed %llu reference pictures we never received (expected after lost frames; "
            "nothing that was decoded used them)",
            static_cast<unsigned long long>(missing_references_));
    }
}

bool D3D11vaDecoder::decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                            std::string &error)
{
    got_frame = false;

    // libavcodec 要求输入后面有 AV_INPUT_BUFFER_PADDING_SIZE 字节的零填充，所以拷一份。
    // 这是压缩后的码流，几十 KB，不是画面数据。
    int result = av_new_packet(packet_, static_cast<int>(size));
    if (result < 0) {
        error = av_error_string("av_new_packet", result);
        return false;
    }
    std::memcpy(packet_->data, data, size);
    packet_->pts = tag;

    ref_allocs_in_packet_ = 0;
    result = avcodec_send_packet(context_, packet_);
    av_packet_unref(packet_);
    if (result < 0) {
        error = av_error_string("avcodec_send_packet", result);
        return false;
    }

    result = avcodec_receive_frame(context_, decoding_);
    if (result == AVERROR(EAGAIN)) {
        return true;
    }
    if (result < 0) {
        error = av_error_string("avcodec_receive_frame", result);
        return false;
    }

    // 第二道保险：万一拿到的不是显存里的帧，当作错误。
    if (decoding_->format != AV_PIX_FMT_D3D11) {
        av_frame_unref(decoding_);
        error = "decoder produced a software frame";
        return false;
    }

    av_frame_unref(current_);
    av_frame_move_ref(current_, decoding_);

    frame.texture = reinterpret_cast<ID3D11Texture2D *>(current_->data[0]);
    frame.array_index = static_cast<uint32_t>(reinterpret_cast<intptr_t>(current_->data[1]));
    frame.width = static_cast<uint32_t>(current_->width);
    frame.height = static_cast<uint32_t>(current_->height);
    frame.tag = current_->pts;
    frame.format = PF_FRAME_FORMAT_D3D11_NV12;
    got_frame = true;
    return true;
}

} // namespace pf::win
