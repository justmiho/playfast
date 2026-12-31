// Android 纯 NDK AMediaCodec 硬件解码器实现：
//   - 仅接受真实硬件组件（严格拒绝 c2.android.* / OMX.google.* / *.sw.* / *software* / c2.goldfish.*）；
//   - 仅支持 4:2:0，收到 4:4:4 码流时立即返回 unsupported；
//   - 首帧从码流提取 SPS/PPS（H.264）、VPS/SPS/PPS（HEVC）或 Sequence Header OBU（AV1）写入 csd-0/csd-1；
//   - 开启 API 30+ 标准低延迟参数 low-latency=1、priority=0、operating-rate=120；
//   - 绑定 ANativeWindow*，releaseOutputBuffer(..., true) 直接将 AHardwareBuffer 零拷贝送显至 SurfaceView；
//   - 处理 OUTPUT_FORMAT_CHANGED 的 crop-left/right/top/bottom 计算真实可见宽高（消除 1088 对齐偏差）。

#include "mediacodec_decoder.h"

#include "../bitstream_dimensions.h"
#include "../log.h"
#include "../net/control_protocol.h"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace pf::android {

namespace {

std::mutex g_names_mutex;
bool g_verified_names_set = false;
std::string g_hw_h264;
std::string g_hw_hevc;
std::string g_hw_av1;

std::string to_lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
}

bool is_software_codec_name(const char *raw_name)
{
    if (raw_name == nullptr || raw_name[0] == '\0') {
        return true;
    }
    const std::string lower = to_lower(raw_name);
    if (lower.rfind("c2.android.", 0) == 0 || lower.rfind("omx.google.", 0) == 0
        || lower.rfind("omx.ffmpeg.", 0) == 0 || lower.rfind("c2.goldfish.", 0) == 0
        || lower.rfind("c2.vda.", 0) == 0) {
        return true;
    }
    if (lower.find(".sw.") != std::string::npos || lower.find("software") != std::string::npos
        || lower.find("google.") != std::string::npos || lower.find("ffmpeg") != std::string::npos) {
        return true;
    }
    return false;
}

const char *codec_mime_type(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "video/avc";
    case PF_CODEC_HEVC:
        return "video/hevc";
    case PF_CODEC_AV1:
        return "video/av01";
    default:
        return nullptr;
    }
}

std::string verified_name_for(pf_codec codec)
{
    const std::lock_guard<std::mutex> lock(g_names_mutex);
    switch (codec) {
    case PF_CODEC_H264:
        return g_hw_h264;
    case PF_CODEC_HEVC:
        return g_hw_hevc;
    case PF_CODEC_AV1:
        return g_hw_av1;
    default:
        return {};
    }
}

std::string probe_single_ndk_hw_codec(pf_codec codec)
{
    const char *mime = codec_mime_type(codec);
    if (mime == nullptr) {
        return {};
    }
    AMediaCodec *mc = AMediaCodec_createDecoderByType(mime);
    if (mc == nullptr) {
        return {};
    }
    std::string result;
    char *raw_name = nullptr;
    if (AMediaCodec_getName(mc, &raw_name) == AMEDIA_OK && raw_name != nullptr) {
        if (!is_software_codec_name(raw_name)) {
            result = raw_name;
        }
        AMediaCodec_releaseName(mc, raw_name);
    }
    AMediaCodec_delete(mc);
    return result;
}

std::string resolve_hw_codec_name(pf_codec codec)
{
    std::string verified = verified_name_for(codec);
    if (!verified.empty()) {
        return is_software_codec_name(verified.c_str()) ? std::string{} : verified;
    }
    {
        const std::lock_guard<std::mutex> lock(g_names_mutex);
        if (g_verified_names_set) {
            return {};
        }
    }
    return probe_single_ndk_hw_codec(codec);
}

struct AnnexBNal {
    size_t start = 0; // 含起始码（00 00 01 或 00 00 00 01）
    size_t payload = 0;
    size_t end = 0;
};

std::vector<AnnexBNal> parse_annex_b(const uint8_t *data, size_t size)
{
    std::vector<AnnexBNal> nals;
    if (data == nullptr || size < 4) {
        return nals;
    }
    size_t i = 0;
    while (i + 3 < size) {
        size_t sc_len = 0;
        if (data[i] == 0 && data[i + 1] == 0) {
            if (data[i + 2] == 1) {
                sc_len = 3;
            } else if (i + 4 <= size && data[i + 2] == 0 && data[i + 3] == 1) {
                sc_len = 4;
            }
        }
        if (sc_len == 0) {
            ++i;
            continue;
        }
        if (!nals.empty()) {
            nals.back().end = i;
        }
        AnnexBNal nal{};
        nal.start = i;
        nal.payload = i + sc_len;
        nal.end = size;
        nals.push_back(nal);
        i += sc_len;
    }
    return nals;
}

bool extract_h264_csd(const uint8_t *data, size_t size, std::vector<uint8_t> &sps, std::vector<uint8_t> &pps)
{
    sps.clear();
    pps.clear();
    for (const AnnexBNal &nal : parse_annex_b(data, size)) {
        if (nal.payload >= nal.end) {
            continue;
        }
        const uint8_t nal_type = data[nal.payload] & 0x1Fu;
        if (nal_type == 7u && sps.empty()) {
            sps.assign(data + nal.start, data + nal.end);
        } else if (nal_type == 8u && pps.empty()) {
            pps.assign(data + nal.start, data + nal.end);
        }
    }
    return !sps.empty() && !pps.empty();
}

bool extract_hevc_csd(const uint8_t *data, size_t size, std::vector<uint8_t> &vps_sps_pps)
{
    vps_sps_pps.clear();
    bool has_sps = false;
    bool has_pps = false;
    for (const AnnexBNal &nal : parse_annex_b(data, size)) {
        if (nal.payload >= nal.end) {
            continue;
        }
        const uint8_t nal_type = (data[nal.payload] >> 1) & 0x3Fu;
        if (nal_type == 32u || nal_type == 33u || nal_type == 34u) {
            vps_sps_pps.insert(vps_sps_pps.end(), data + nal.start, data + nal.end);
            if (nal_type == 33u) {
                has_sps = true;
            } else if (nal_type == 34u) {
                has_pps = true;
            }
        }
    }
    return has_sps && has_pps;
}

bool read_leb128(const uint8_t *data, size_t size, size_t &pos, uint64_t &out)
{
    out = 0;
    for (int i = 0; i < 8; ++i) {
        if (pos >= size) {
            return false;
        }
        const uint8_t byte = data[pos++];
        out |= static_cast<uint64_t>(byte & 0x7Fu) << (i * 7);
        if ((byte & 0x80u) == 0) {
            return true;
        }
    }
    return false;
}

bool extract_av1_sequence_header(const uint8_t *data, size_t size, std::vector<uint8_t> &seq_obu)
{
    seq_obu.clear();
    size_t pos = 0;
    while (pos < size) {
        const size_t obu_start = pos;
        const uint8_t hdr = data[pos++];
        if ((hdr & 0x80u) != 0) {
            return false; // forbidden bit
        }
        const uint8_t obu_type = (hdr >> 3) & 0x0Fu;
        const bool has_ext = (hdr & 0x04u) != 0;
        const bool has_size = (hdr & 0x02u) != 0;
        if (has_ext) {
            if (pos >= size) {
                return false;
            }
            ++pos;
        }
        if (!has_size) {
            if (obu_type == 1u) {
                seq_obu.assign(data + obu_start, data + size);
                return true;
            }
            return false;
        }
        uint64_t payload_len = 0;
        if (!read_leb128(data, size, pos, payload_len) || payload_len > size - pos) {
            return false;
        }
        const size_t obu_end = pos + static_cast<size_t>(payload_len);
        if (obu_type == 1u) {
            seq_obu.assign(data + obu_start, data + obu_end);
            return true;
        }
        pos = obu_end;
    }
    return false;
}

class MediaCodecDecoder final : public VideoDecoder {
public:
    MediaCodecDecoder(ANativeWindow *window, pf_codec codec, uint32_t reference_window, std::string hw_name)
        : window_(window)
        , codec_(codec)
        , reference_window_(std::max<uint32_t>(reference_window, 1u))
        , hw_name_(std::move(hw_name))
    {
        if (window_ != nullptr) {
            ANativeWindow_acquire(window_);
        }
    }

    ~MediaCodecDecoder() override
    {
        release_codec();
        if (window_ != nullptr) {
            ANativeWindow_release(window_);
            window_ = nullptr;
        }
    }

    bool init(std::string &error)
    {
        if (window_ == nullptr) {
            error = "native window is null";
            return false;
        }
        if (hw_name_.empty() || is_software_codec_name(hw_name_.c_str())) {
            error = "no hardware MediaCodec component available (refusing software decode)";
            return false;
        }
        mc_ = AMediaCodec_createCodecByName(hw_name_.c_str());
        if (mc_ == nullptr) {
            error = "AMediaCodec_createCodecByName(" + hw_name_ + ") failed";
            return false;
        }
        char *actual = nullptr;
        if (AMediaCodec_getName(mc_, &actual) == AMEDIA_OK && actual != nullptr) {
            const bool sw = is_software_codec_name(actual);
            if (!sw) {
                hw_name_ = actual;
            }
            AMediaCodec_releaseName(mc_, actual);
            if (sw) {
                error = "MediaCodec resolved to software decoder (forbidden)";
                release_codec();
                return false;
            }
        }
        return true;
    }

    bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                std::string &error) override
    {
        got_frame = false;
        if (mc_ == nullptr || window_ == nullptr) {
            error = "MediaCodec decoder not initialized";
            return false;
        }
        if (data == nullptr || size == 0) {
            return true;
        }
        uint32_t parsed_w = 0;
        uint32_t parsed_h = 0;
        const bool has_dims = parse_bitstream_dimensions(codec_, data, size, parsed_w, parsed_h);
        if (configured_ && has_dims && (parsed_w != configured_width_ || parsed_h != configured_height_)) {
            log(PF_LOG_INFO, "mediacodec: keyframe resolution changed %ux%u -> %ux%u; reconfiguring decoder",
                configured_width_, configured_height_, parsed_w, parsed_h);
            release_codec();
            if (!init(error)) {
                return false;
            }
        }
        if (!configured_) {
            if (!configure_and_start(data, size, has_dims ? parsed_w : 0u, has_dims ? parsed_h : 0u, error)) {
                return false;
            }
        }

        // 喂入访问单元（最多等待 20 ms 拿输入槽位）。
        const ssize_t in_idx = AMediaCodec_dequeueInputBuffer(mc_, 20000);
        if (in_idx >= 0) {
            size_t cap = 0;
            uint8_t *buf = AMediaCodec_getInputBuffer(mc_, static_cast<size_t>(in_idx), &cap);
            if (buf == nullptr || cap < size) {
                AMediaCodec_queueInputBuffer(mc_, static_cast<size_t>(in_idx), 0, 0, tag, 0);
                error = "MediaCodec input buffer too small (" + std::to_string(cap) + " < " + std::to_string(size) + ")";
                return false;
            }
            std::memcpy(buf, data, size);
            const media_status_t qst =
                AMediaCodec_queueInputBuffer(mc_, static_cast<size_t>(in_idx), 0, size, tag, 0);
            if (qst != AMEDIA_OK) {
                error = "AMediaCodec_queueInputBuffer failed: " + std::to_string(static_cast<int>(qst));
                return false;
            }
        } else if (in_idx != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
            error = "AMediaCodec_dequeueInputBuffer failed: " + std::to_string(static_cast<long>(in_idx));
            return false;
        }

        // 排空已就绪输出帧；若一次吐出多帧，仅将最新一帧 render=true 送显以保持超低延迟。
        AMediaCodecBufferInfo info{};
        ssize_t last_out_idx = -1;
        AMediaCodecBufferInfo last_info{};
        int64_t wait_us = 2000;
        for (int iter = 0; iter < 16; ++iter) {
            const ssize_t out_idx = AMediaCodec_dequeueOutputBuffer(mc_, &info, wait_us);
            wait_us = 0;
            if (out_idx >= 0) {
                if (last_out_idx >= 0) {
                    AMediaCodec_releaseOutputBuffer(mc_, static_cast<size_t>(last_out_idx), false);
                }
                last_out_idx = out_idx;
                last_info = info;
                continue;
            }
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                refresh_output_dimensions();
                continue;
            }
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED || out_idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                break;
            }
            error = "AMediaCodec_dequeueOutputBuffer failed: " + std::to_string(static_cast<long>(out_idx));
            if (last_out_idx >= 0) {
                AMediaCodec_releaseOutputBuffer(mc_, static_cast<size_t>(last_out_idx), false);
            }
            return false;
        }

        if (last_out_idx >= 0) {
            const media_status_t rst =
                AMediaCodec_releaseOutputBuffer(mc_, static_cast<size_t>(last_out_idx), true);
            if (rst != AMEDIA_OK) {
                error = "AMediaCodec_releaseOutputBuffer(render=true) failed: " + std::to_string(static_cast<int>(rst));
                return false;
            }
            frame = {};
            frame.format = PF_FRAME_FORMAT_ANDROID_SURFACE;
            frame.texture = nullptr;
            frame.array_index = 0;
            frame.width = visible_width_;
            frame.height = visible_height_;
            frame.tag = last_info.presentationTimeUs;
            got_frame = true;
        }
        return true;
    }

    bool set_native_window(void *native_window, std::string &error) override
    {
        auto *next_win = static_cast<ANativeWindow *>(native_window);
        if (next_win == nullptr) {
            error = "cannot rebind null native window";
            return false;
        }
        if (next_win == window_) {
            return true;
        }
        ANativeWindow_acquire(next_win);
        if (configured_ && mc_ != nullptr) {
            const media_status_t st = AMediaCodec_setOutputSurface(mc_, next_win);
            if (st != AMEDIA_OK) {
                ANativeWindow_release(next_win);
                error = "AMediaCodec_setOutputSurface failed: " + std::to_string(static_cast<int>(st));
                return false;
            }
        }
        if (window_ != nullptr) {
            ANativeWindow_release(window_);
        }
        window_ = next_win;
        return true;
    }

    uint32_t reference_window() const override { return reference_window_; }
    pf_codec codec() const override { return codec_; }
    const char *name() const override { return hw_name_.c_str(); }

private:
    bool configure_and_start(const uint8_t *data, size_t size, uint32_t parsed_w, uint32_t parsed_h, std::string &error)
    {
        const char *mime = codec_mime_type(codec_);
        if (mime == nullptr) {
            error = "unsupported codec";
            return false;
        }
        const uint32_t init_w = parsed_w > 0 ? parsed_w : 1920u;
        const uint32_t init_h = parsed_h > 0 ? parsed_h : 1080u;
        AMediaFormat *fmt = AMediaFormat_new();
        AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, static_cast<int32_t>(init_w));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, static_cast<int32_t>(init_h));
        // API 30+ 标准低延迟与实时调度参数，消除多帧重排缓冲。
        // 不设虚抬的 MAX_WIDTH/MAX_HEIGHT=3840x2160，避免部分 OMX 解码器误报输出尺寸为 4K。
        AMediaFormat_setInt32(fmt, "low-latency", 1);
        AMediaFormat_setInt32(fmt, "priority", 0);
        AMediaFormat_setInt32(fmt, "operating-rate", 120);

        std::vector<uint8_t> csd0;
        std::vector<uint8_t> csd1;
        if (codec_ == PF_CODEC_H264) {
            if (extract_h264_csd(data, size, csd0, csd1)) {
                AMediaFormat_setBuffer(fmt, "csd-0", csd0.data(), csd0.size());
                AMediaFormat_setBuffer(fmt, "csd-1", csd1.data(), csd1.size());
            }
        } else if (codec_ == PF_CODEC_HEVC) {
            if (extract_hevc_csd(data, size, csd0)) {
                AMediaFormat_setBuffer(fmt, "csd-0", csd0.data(), csd0.size());
            }
        } else if (codec_ == PF_CODEC_AV1) {
            if (extract_av1_sequence_header(data, size, csd0)) {
                AMediaFormat_setBuffer(fmt, "csd-0", csd0.data(), csd0.size());
            }
        }

        const media_status_t cfg = AMediaCodec_configure(mc_, fmt, window_, nullptr, 0);
        AMediaFormat_delete(fmt);
        if (cfg != AMEDIA_OK) {
            error = "AMediaCodec_configure(" + hw_name_ + ") failed: " + std::to_string(static_cast<int>(cfg));
            return false;
        }
        const media_status_t st = AMediaCodec_start(mc_);
        if (st != AMEDIA_OK) {
            error = "AMediaCodec_start(" + hw_name_ + ") failed: " + std::to_string(static_cast<int>(st));
            return false;
        }
        configured_ = true;
        has_parsed_dims_ = (parsed_w > 0 && parsed_h > 0);
        configured_width_ = init_w;
        configured_height_ = init_h;
        visible_width_ = init_w;
        visible_height_ = init_h;
        log(PF_LOG_INFO, "mediacodec: started hardware decoder '%s' (%s, %ux%u, parsed=%d, low-latency=1)",
            hw_name_.c_str(), mime, init_w, init_h, has_parsed_dims_ ? 1 : 0);
        return true;
    }

    void refresh_output_dimensions()
    {
        AMediaFormat *out_fmt = AMediaCodec_getOutputFormat(mc_);
        if (out_fmt == nullptr) {
            return;
        }
        int32_t w = 0;
        int32_t h = 0;
        AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_WIDTH, &w);
        AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
        int32_t cl = 0;
        int32_t cr = 0;
        int32_t ct = 0;
        int32_t cb = 0;
        const bool has_crop = AMediaFormat_getInt32(out_fmt, "crop-left", &cl)
            && AMediaFormat_getInt32(out_fmt, "crop-right", &cr)
            && AMediaFormat_getInt32(out_fmt, "crop-top", &ct)
            && AMediaFormat_getInt32(out_fmt, "crop-bottom", &cb)
            && cr >= cl && cb >= ct;
        if (has_crop) {
            visible_width_ = static_cast<uint32_t>(cr - cl + 1);
            visible_height_ = static_cast<uint32_t>(cb - ct + 1);
        } else if (has_parsed_dims_) {
            // 部分 OMX 解码器在无 crop-* 时会返回 16 对齐尺寸或缓冲区最大尺寸，保持 SPS/OBU 解析出的精确像素尺寸。
            visible_width_ = configured_width_;
            visible_height_ = configured_height_;
        } else if (w > 0 && h > 0) {
            visible_width_ = static_cast<uint32_t>(w);
            visible_height_ = static_cast<uint32_t>(h);
        }
        AMediaFormat_delete(out_fmt);
        log(PF_LOG_INFO, "mediacodec: output format changed -> reported=%dx%d crop=%d visible=%ux%u",
            w, h, has_crop ? 1 : 0, visible_width_, visible_height_);
    }

    void release_codec()
    {
        if (mc_ != nullptr) {
            if (configured_) {
                AMediaCodec_stop(mc_);
                configured_ = false;
            }
            AMediaCodec_delete(mc_);
            mc_ = nullptr;
        }
    }

    ANativeWindow *window_ = nullptr;
    AMediaCodec *mc_ = nullptr;
    pf_codec codec_ = PF_CODEC_H264;
    uint32_t reference_window_ = 1;
    std::string hw_name_;
    bool configured_ = false;
    bool has_parsed_dims_ = false;
    uint32_t configured_width_ = 0;
    uint32_t configured_height_ = 0;
    uint32_t visible_width_ = 0;
    uint32_t visible_height_ = 0;
};

} // namespace

void set_verified_hw_decoder_names(const char *h264_name, const char *hevc_name, const char *av1_name)
{
    auto clean = [](const char *s) -> std::string {
        if (s == nullptr || s[0] == '\0' || is_software_codec_name(s)) {
            return {};
        }
        return std::string(s);
    };
    const std::lock_guard<std::mutex> lock(g_names_mutex);
    g_hw_h264 = clean(h264_name);
    g_hw_hevc = clean(hevc_name);
    g_hw_av1 = clean(av1_name);
    g_verified_names_set = true;
}

uint32_t probe_mediacodec_hw_codecs()
{
    uint32_t mask = 0;
    if (!resolve_hw_codec_name(PF_CODEC_H264).empty()) {
        mask |= PF_FORMAT_BIT_H264;
    }
    if (!resolve_hw_codec_name(PF_CODEC_HEVC).empty()) {
        mask |= PF_FORMAT_BIT_HEVC;
    }
    if (!resolve_hw_codec_name(PF_CODEC_AV1).empty()) {
        mask |= PF_FORMAT_BIT_AV1;
    }
    return mask;
}

std::unique_ptr<VideoDecoder> create_mediacodec_decoder(void *native_window, pf_codec codec, bool chroma_444,
                                                        uint32_t reference_window, bool &unsupported,
                                                        std::string &error)
{
    unsupported = false;
    if (chroma_444) {
        unsupported = true;
        error = "Android MediaCodec hardware decoder supports 4:2:0 only";
        return nullptr;
    }
    const std::string hw_name = resolve_hw_codec_name(codec);
    if (hw_name.empty()) {
        unsupported = true;
        error = std::string("no hardware MediaCodec decoder available for ") + net::codec_name(codec);
        return nullptr;
    }
    auto dec = std::make_unique<MediaCodecDecoder>(static_cast<ANativeWindow *>(native_window), codec,
                                                   reference_window, hw_name);
    if (!dec->init(error)) {
        unsupported = (error.find("software") != std::string::npos || error.find("no hardware") != std::string::npos);
        return nullptr;
    }
    return dec;
}

} // namespace pf::android
