// playfast-refprobe
//
// 回答"这台机器的硬件编码器（NVIDIA NVENC / Intel VPL / AMD AMF）听不听参考帧控制（参考帧失效 RFI）"。
//
// 默认走产品实际的零拷贝 D3D11 硬件编码器 + 硬件解码器管线（支持 4:2:0 与 4:4:4）：
//   合成 GPU BGRA 画面 -> VideoConverter (NV12 / AYUV) -> create_hw_encoder -> 双路 create_hw_decoder (A/B)
//   解码器 A 每帧都收；解码器 B 中途丢几帧并在恢复帧发起 FrameRequest::recover，逐帧比对 B 与 A 是否逐字节一致。
// 指定 --encoder vpl-raw（或使用 VPL 专有的 --mode prefer|prefer+reject|ltr）时，保留底层 VPL mfxExtAVCRefListCtrl 探针。
//
// 用法见 --help。只是开发和排障用的命令行工具，不随产品发布。

#include "playfast/core.h"

#include "net/control_protocol.h"
#include "win/d3d11_util.h"
#include "win/d3d11va_decoder.h"
#include "win/hw_decoder.h"
#include "win/hw_encoder.h"
#include "win/video_converter.h"

#include <vpl/mfx.h>

#include <dxgi1_4.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using pf::win::ComPtr;

namespace {

struct Options {
    pf_codec pf_codec_id = PF_CODEC_HEVC;
    mfxU32 codec = MFX_CODEC_HEVC;
    std::string encoder = "auto"; // auto | nvenc | amf | vpl | vpl-raw
    int adapter_index = -1;       // -1 = 按显示输出或 --encoder 厂商自动挑卡
    bool chroma_444 = false;
    uint32_t width = 1920;
    uint32_t height = 1080;
    int frames = 44;
    int refs = 12;          // 参考帧窗口 / NumRefFrame
    int active = 0;         // NumRefActiveP，0 = 让编码器自己定
    int pref = 0;           // PRefType：0 默认，1 simple，2 pyramid
    int gpb = 0;            // 0 默认，1 on，2 off（只对 HEVC 有意义）
    std::string mode = "reject";
    int lose_first = 20;    // B 收不到 [lose_first, lose_first + lose_count)
    int lose_count = 3;
    int persist = -1;       // 从恢复帧起，连续多少帧带着拒绝表；-1 = refs + 2
    int ltr_age = 6;        // ltr 模式：长期参考帧在丢包点之前多少帧
    int order_offset = 0;   // 给 FrameOrder 加一个偏移，看运行时认的是我们给的编号还是它自己数的
    int tu = 4;
    bool low_power = true;
    bool info = true;       // 向编码器要每帧实际用了哪些参考帧（mfxExtAVCEncodedFrameInfo）
    int bitrate_kbps = 20000;
    bool verbose = false;
};

void usage()
{
    std::printf(
        "playfast-refprobe [options]\n"
        "  --encoder auto|nvenc|amf|vpl|vpl-raw   default auto\n"
        "  --adapter <index>                      DXGI adapter index (default: auto)\n"
        "  --codec hevc|h264|av1                  default hevc\n"
        "  --chroma 420|444                       default 420\n"
        "  --refs <n>               reference window / NumRefFrame, default 12\n"
        "  --mode <m>               what to tell the encoder on the first frame after the loss:\n"
        "       none                  nothing (baseline: decoder B must end up broken)\n"
        "       reject                Reference Frame Invalidation (default)\n"
        "       idr                   force an IDR keyframe\n"
        "       prefer|prefer+reject|ltr  VPL-raw low-level mfxExtAVCRefListCtrl modes\n"
        "  --lose <first>:<count>   frames decoder B never gets, default 20:3\n"
        "  --frames <n>             default 44\n"
        "  --size <w>x<h>           default 1920x1080\n"
        "  --bitrate <kbps>         default 20000\n"
        "  --verbose on|off         print every frame, default off (only the interesting ones)\n"
        "  (VPL-raw extra options: --active <n>, --pref default|simple|pyramid, --gpb default|on|off,\n"
        "   --persist <n>, --ltr-age <n>, --order-offset <n>, --tu <1..7>, --lowpower on|off, --info on|off)\n");
}

// "20:3"、"1920x1080" 这种"两个数中间夹一个分隔符"的参数。
bool parse_pair(const char *text, char separator, long &first, long &second)
{
    char *end = nullptr;
    first = std::strtol(text, &end, 10);
    if (end == text || *end != separator) {
        return false;
    }
    const char *rest = end + 1;
    second = std::strtol(rest, &end, 10);
    return end != rest && *end == '\0';
}

bool parse_options(int argc, char *argv[], Options &options)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            return false;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "missing value for %s\n", argv[i]);
            return false;
        }
        const std::string_view value = argv[++i];
        const int number = std::atoi(argv[i]);
        if (arg == "--codec") {
            if (value == "h264") {
                options.pf_codec_id = PF_CODEC_H264;
                options.codec = MFX_CODEC_AVC;
            } else if (value == "hevc") {
                options.pf_codec_id = PF_CODEC_HEVC;
                options.codec = MFX_CODEC_HEVC;
            } else if (value == "av1") {
                options.pf_codec_id = PF_CODEC_AV1;
                options.codec = MFX_CODEC_AV1;
            } else {
                std::fprintf(stderr, "unknown codec: %s\n", argv[i]);
                return false;
            }
        } else if (arg == "--encoder") {
            if (value == "auto" || value == "nvenc" || value == "amf" || value == "vpl" || value == "vpl-raw") {
                options.encoder = std::string(value);
            } else {
                std::fprintf(stderr, "unknown encoder: %s\n", argv[i]);
                return false;
            }
        } else if (arg == "--adapter") {
            if (number < 0) {
                std::fprintf(stderr, "--adapter requires non-negative index\n");
                return false;
            }
            options.adapter_index = number;
        } else if (arg == "--chroma") {
            if (value == "420" || value == "4:2:0") {
                options.chroma_444 = false;
            } else if (value == "444" || value == "4:4:4") {
                options.chroma_444 = true;
            } else {
                std::fprintf(stderr, "unknown chroma: %s\n", argv[i]);
                return false;
            }
        } else if (arg == "--refs") {
            options.refs = number;
        } else if (arg == "--active") {
            options.active = number;
        } else if (arg == "--pref") {
            options.pref = value == "simple" ? 1 : value == "pyramid" ? 2 : 0;
        } else if (arg == "--gpb") {
            options.gpb = value == "on" ? 1 : value == "off" ? 2 : 0;
        } else if (arg == "--mode") {
            options.mode = value;
        } else if (arg == "--lose") {
            long first = 0;
            long count = 0;
            if (!parse_pair(argv[i], ':', first, count)) {
                std::fprintf(stderr, "--lose wants <first>:<count>\n");
                return false;
            }
            options.lose_first = static_cast<int>(first);
            options.lose_count = static_cast<int>(count);
        } else if (arg == "--persist") {
            options.persist = number;
        } else if (arg == "--ltr-age") {
            options.ltr_age = number;
        } else if (arg == "--order-offset") {
            options.order_offset = number;
        } else if (arg == "--frames") {
            options.frames = number;
        } else if (arg == "--size") {
            long width = 0;
            long height = 0;
            if (!parse_pair(argv[i], 'x', width, height) || width < 64 || height < 64 || width > 8192
                || height > 8192) {
                std::fprintf(stderr, "--size wants <w>x<h>\n");
                return false;
            }
            options.width = static_cast<uint32_t>(width);
            options.height = static_cast<uint32_t>(height);
        } else if (arg == "--tu") {
            options.tu = number;
        } else if (arg == "--bitrate") {
            options.bitrate_kbps = number;
        } else if (arg == "--lowpower") {
            options.low_power = value != "off";
        } else if (arg == "--info") {
            options.info = value != "off";
        } else if (arg == "--verbose") {
            options.verbose = value != "off";
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i - 1]);
            return false;
        }
    }
    static const char *const modes[] = {"none", "reject", "prefer", "prefer+reject", "ltr", "idr"};
    if (std::find(std::begin(modes), std::end(modes), options.mode) == std::end(modes)) {
        std::fprintf(stderr, "unknown mode: %s\n", options.mode.c_str());
        return false;
    }
    if (options.persist < 0) {
        options.persist = options.refs + 2;
    }
    if (options.lose_first < 2 || options.lose_count < 1 || options.lose_count > 16
        || options.lose_first + options.lose_count >= options.frames || options.refs < 1 || options.refs > 16) {
        std::fprintf(stderr, "bad --lose / --frames / --refs combination\n");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 合成画面

// 16x16 的色块拼成的纹理，块内带一点渐变：细节足够让运动估计找得准，
// 参考错了帧时解出来的画面也会明显不一样。
uint8_t texture_at(uint32_t x, uint32_t y)
{
    uint32_t h = (x >> 4) * 0x9e3779b1u ^ (y >> 4) * 0x85ebca77u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return static_cast<uint8_t>(40 + (h & 0x7f) + (x & 15) + (y & 15));
}

// 第 n 帧：整张纹理每帧平移 (4, 2) 个像素，上面再压三个各走各的方块。
void draw_frame(uint32_t n, uint32_t width, uint32_t height, std::vector<uint8_t> &luma, std::vector<uint8_t> &chroma)
{
    luma.resize(static_cast<size_t>(width) * height);
    chroma.resize(static_cast<size_t>(width) * (height / 2));
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t *row = luma.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            row[x] = texture_at(x + 4 * n, y + 2 * n);
        }
    }
    for (uint32_t y = 0; y < height / 2; ++y) {
        uint8_t *row = chroma.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width / 2; ++x) {
            const uint8_t t = texture_at(2 * x + 4 * n, 2 * y + 2 * n);
            row[2 * x] = static_cast<uint8_t>(112 + (t >> 3));
            row[2 * x + 1] = static_cast<uint8_t>(144 - (t >> 3));
        }
    }
    const auto box = [&](uint32_t left, uint32_t top, uint32_t size, uint8_t value) {
        for (uint32_t y = top; y < std::min(top + size, height); ++y) {
            std::memset(luma.data() + static_cast<size_t>(y) * width + std::min(left, width),
                        value, std::min(size, width - std::min(left, width)));
        }
    };
    box((n * 23) % (width - 200), 100, 160, 235);
    box(width - 260 - (n * 17) % (width - 400), height / 2, 200, 16);
    box(width / 2, (n * 13) % (height - 150), 120, 200);
}

double psnr(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
{
    if (a.size() != b.size() || a.empty()) {
        return 0.0;
    }
    uint64_t sum = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        const int d = static_cast<int>(a[i]) - static_cast<int>(b[i]);
        sum += static_cast<uint64_t>(d * d);
    }
    if (sum == 0) {
        return 999.0; // 一模一样
    }
    const double mse = static_cast<double>(sum) / static_cast<double>(a.size());
    return 10.0 * std::log10(255.0 * 255.0 / mse);
}

// ---------------------------------------------------------------- 解码和回读

// core 的日志（包括 FFmpeg 的警告和错误）先攒着，由主循环挑时候打印。
std::vector<std::string> g_log;

void collect_log(pf_log_level level, const char *message, void *)
{
    if (level >= PF_LOG_WARNING) {
        g_log.emplace_back(message);
    }
}

void flush_log(const char *who)
{
    for (const std::string &line : g_log) {
        std::printf("        [%s] %s\n", who, line.c_str());
    }
    g_log.clear();
}

struct Decoder {
    std::unique_ptr<pf::win::D3D11vaDecoder> impl;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<uint8_t> luma; // 最近解出来的一帧
    bool have = false;
};

// 解一帧并把亮度平面读回内存。只有这个工具这么做，产品里画面不离开显存。
bool decode_and_read(Decoder &decoder, ID3D11Device *device, ID3D11DeviceContext *context, const uint8_t *data,
                     size_t size, int tag, uint32_t width, uint32_t height, std::string &error)
{
    decoder.have = false;
    pf::win::DecodedFrame frame;
    bool got = false;
    if (!decoder.impl->decode(data, size, tag, frame, got, error)) {
        return false;
    }
    if (!got) {
        error = "no output for this access unit";
        return true;
    }
    if (frame.tag != tag) {
        error = "output is frame " + std::to_string(frame.tag) + ", not the one just fed";
    }
    auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
    if (!decoder.staging) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.ArraySize = 1;
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &decoder.staging))) {
            error = "cannot create a staging texture";
            return false;
        }
    }
    context->CopySubresourceRegion(decoder.staging.Get(), 0, 0, 0, 0, texture, frame.array_index, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(decoder.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        error = "cannot map the staging texture";
        return false;
    }
    decoder.luma.resize(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(decoder.luma.data() + static_cast<size_t>(y) * width,
                    static_cast<const uint8_t *>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, width);
    }
    context->Unmap(decoder.staging.Get(), 0);
    decoder.have = true;
    return true;
}

// 这个进程现在占着多少显存，MB。核显没有独立显存，占的是共享的系统内存，也算在这里。
// 用来看参考帧窗口开大之后编码器多占多少：同一组参数只改 --refs，比较两次运行的数字。
double gpu_memory_mb(ID3D11Device *device)
{
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> adapter3;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) || FAILED(dxgi_device->GetAdapter(&adapter))
        || FAILED(adapter.As(&adapter3))) {
        return -1.0;
    }
    uint64_t bytes = 0;
    for (const DXGI_MEMORY_SEGMENT_GROUP group : {DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL}) {
        DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, group, &memory))) {
            bytes += memory.CurrentUsage;
        }
    }
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

// ---------------------------------------------------------------- VPL

std::string status_string(mfxStatus status)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "mfxStatus %d", static_cast<int>(status));
    return buffer;
}

void set_filter_u32(mfxLoader loader, const char *name, mfxU32 value)
{
    mfxConfig config = MFXCreateConfig(loader);
    mfxVariant variant{};
    variant.Version.Version = MFX_VARIANT_VERSION;
    variant.Type = MFX_VARIANT_TYPE_U32;
    variant.Data.U32 = value;
    MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8 *>(name), variant);
}

const char *onoff(mfxU16 value)
{
    return value == MFX_CODINGOPTION_ON ? "on" : value == MFX_CODINGOPTION_OFF ? "off" : "unset";
}

std::string frame_type_string(mfxU16 type)
{
    std::string out;
    if (type & MFX_FRAMETYPE_IDR) {
        out += "IDR";
    } else if (type & MFX_FRAMETYPE_I) {
        out += "I";
    } else if (type & MFX_FRAMETYPE_P) {
        out += "P";
    } else if (type & MFX_FRAMETYPE_B) {
        out += "B";
    } else {
        out += "?";
    }
    if (type & MFX_FRAMETYPE_REF) {
        out += "+ref";
    }
    return out;
}

void clear_list_control(mfxExtAVCRefListCtrl &list)
{
    list = {};
    list.Header.BufferId = MFX_EXTBUFF_AVC_REFLIST_CTRL;
    list.Header.BufferSz = sizeof(list);
    for (auto &entry : list.PreferredRefList) {
        entry.FrameOrder = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
    }
    for (auto &entry : list.RejectedRefList) {
        entry.FrameOrder = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
    }
    for (auto &entry : list.LongTermRefList) {
        entry.FrameOrder = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
    }
}

// 这一帧要不要带参考帧控制，带什么。返回文字说明（空 = 不带）。
std::string fill_list_control(const Options &options, int n, mfxExtAVCRefListCtrl &list, bool &force_idr)
{
    clear_list_control(list);
    force_idr = false;
    const int first = options.lose_first;
    const int recovery = first + options.lose_count; // 丢完之后的第一帧
    const int last_good = first - 1;
    const mfxU32 offset = static_cast<mfxU32>(options.order_offset);
    const std::string &mode = options.mode;
    std::string text;

    if (mode == "idr") {
        force_idr = n == recovery;
        return force_idr ? "force IDR" : "";
    }

    const int ltr_frame = first - options.ltr_age;
    if (mode == "ltr" && n == ltr_frame + 1) {
        list.LongTermRefList[0].FrameOrder = static_cast<mfxU32>(ltr_frame) + offset;
        list.LongTermRefList[0].PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        return "mark " + std::to_string(ltr_frame) + " long-term";
    }

    const bool reject = mode == "reject" || mode == "prefer+reject" || mode == "ltr";
    if (reject && n >= recovery && n < recovery + options.persist) {
        for (int i = 0; i < options.lose_count; ++i) {
            list.RejectedRefList[i].FrameOrder = static_cast<mfxU32>(first + i) + offset;
            list.RejectedRefList[i].PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        }
        text += "reject " + std::to_string(first) + ".." + std::to_string(recovery - 1);
    }
    if (n == recovery && (mode == "prefer" || mode == "prefer+reject" || mode == "ltr")) {
        const int target = mode == "ltr" ? ltr_frame : last_good;
        list.PreferredRefList[0].FrameOrder = static_cast<mfxU32>(target) + offset;
        list.PreferredRefList[0].PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        list.NumRefIdxL0Active = 1;
        list.NumRefIdxL1Active = 1;
        text += (text.empty() ? "" : ", ") + std::string("prefer ") + std::to_string(target);
    }
    return text;
}

struct HwDecoderBox {
    std::unique_ptr<pf::VideoDecoder> impl;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<uint8_t> planes;
    bool have = false;
};

bool decode_and_read_all_planes(HwDecoderBox &dec, ID3D11Device *device, ID3D11DeviceContext *context,
                                const uint8_t *data, size_t size, int tag, uint32_t width, uint32_t height,
                                std::string &error)
{
    dec.have = false;
    pf::DecodedFrame frame{};
    bool got = false;
    if (!dec.impl->decode(data, size, tag, frame, got, error)) {
        return false;
    }
    if (!got) {
        error = "no output for this access unit";
        return true;
    }
    if (frame.tag != tag) {
        error = "output is frame " + std::to_string(frame.tag) + ", not the one just fed";
    }

    auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
    D3D11_TEXTURE2D_DESC src_desc{};
    texture->GetDesc(&src_desc);
    const uint32_t slices = (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) ? 3u : 1u;

    if (dec.staging) {
        D3D11_TEXTURE2D_DESC st_desc{};
        dec.staging->GetDesc(&st_desc);
        if (st_desc.Width != src_desc.Width || st_desc.Height != src_desc.Height || st_desc.Format != src_desc.Format
            || st_desc.ArraySize != slices) {
            dec.staging.Reset();
        }
    }
    if (!dec.staging) {
        D3D11_TEXTURE2D_DESC desc = src_desc;
        desc.ArraySize = slices;
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &dec.staging))) {
            error = "cannot create staging texture for decoded output";
            return false;
        }
    }

    for (uint32_t s = 0; s < slices; ++s) {
        context->CopySubresourceRegion(dec.staging.Get(), D3D11CalcSubresource(0, s, 1), 0, 0, 0, texture,
                                       D3D11CalcSubresource(0, frame.array_index + s, src_desc.MipLevels), nullptr);
    }

    dec.planes.clear();
    if (frame.format == PF_FRAME_FORMAT_D3D11_NV12) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(dec.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            error = "cannot map NV12 staging texture";
            return false;
        }
        dec.planes.resize(static_cast<size_t>(width) * height + static_cast<size_t>(width) * (height / 2));
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        uint8_t *dst = dec.planes.data();
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * width, base + static_cast<size_t>(y) * mapped.RowPitch, width);
        }
        const uint8_t *uv_base = base + static_cast<size_t>(src_desc.Height) * mapped.RowPitch;
        uint8_t *uv_dst = dst + static_cast<size_t>(width) * height;
        for (uint32_t y = 0; y < height / 2; ++y) {
            std::memcpy(uv_dst + static_cast<size_t>(y) * width, uv_base + static_cast<size_t>(y) * mapped.RowPitch,
                        width);
        }
        context->Unmap(dec.staging.Get(), 0);
    } else if (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) {
        dec.planes.resize(static_cast<size_t>(width) * height * 3u);
        for (uint32_t s = 0; s < 3; ++s) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(dec.staging.Get(), D3D11CalcSubresource(0, s, 1), D3D11_MAP_READ, 0, &mapped))) {
                error = "cannot map YUV444 staging slice";
                return false;
            }
            const auto *base = static_cast<const uint8_t *>(mapped.pData);
            uint8_t *dst = dec.planes.data() + static_cast<size_t>(s) * width * height;
            for (uint32_t y = 0; y < height; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * width, base + static_cast<size_t>(y) * mapped.RowPitch,
                            width);
            }
            context->Unmap(dec.staging.Get(), D3D11CalcSubresource(0, s, 1));
        }
    } else if (frame.format == PF_FRAME_FORMAT_D3D11_AYUV) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(dec.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            error = "cannot map AYUV staging texture";
            return false;
        }
        dec.planes.resize(static_cast<size_t>(width) * height * 3u);
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        uint8_t *y_dst = dec.planes.data();
        uint8_t *u_dst = y_dst + static_cast<size_t>(width) * height;
        uint8_t *v_dst = u_dst + static_cast<size_t>(width) * height;
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t *row = base + static_cast<size_t>(y) * mapped.RowPitch;
            for (uint32_t x = 0; x < width; ++x) {
                v_dst[static_cast<size_t>(y) * width + x] = row[4u * x + 0u];
                u_dst[static_cast<size_t>(y) * width + x] = row[4u * x + 1u];
                y_dst[static_cast<size_t>(y) * width + x] = row[4u * x + 2u];
            }
        }
        context->Unmap(dec.staging.Get(), 0);
    } else {
        error = "unexpected decoded frame format";
        return false;
    }

    dec.have = true;
    return true;
}

void draw_bgra_frame(uint32_t n, uint32_t width, uint32_t height, std::vector<uint8_t> &bgra,
                     std::vector<uint8_t> &ref_luma)
{
    bgra.resize(static_cast<size_t>(width) * height * 4u);
    ref_luma.resize(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t t = texture_at(x + 4u * n, y + 2u * n);
            uint8_t r = t;
            uint8_t g = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(t) + ((x & 1u) ? 20 : -20), 0, 255));
            uint8_t b = static_cast<uint8_t>(255u - t);
            row[4u * x + 0u] = b;
            row[4u * x + 1u] = g;
            row[4u * x + 2u] = r;
            row[4u * x + 3u] = 255u;
        }
    }
    auto box = [&](uint32_t left, uint32_t top, uint32_t size, uint8_t r, uint8_t g, uint8_t b) {
        for (uint32_t y = top; y < std::min(top + size, height); ++y) {
            uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
            for (uint32_t x = left; x < std::min(left + size, width); ++x) {
                row[4u * x + 0u] = b;
                row[4u * x + 1u] = g;
                row[4u * x + 2u] = r;
                row[4u * x + 3u] = 255u;
            }
        }
    };
    box((n * 23u) % (width - 200u), 100u, 160u, 240u, 40u, 40u);
    box(width - 260u - (n * 17u) % (width - 400u), height / 2u, 200u, 20u, 220u, 60u);
    box(width / 2u, (n * 13u) % (height - 150u), 120u, 40u, 80u, 245u);

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
        uint8_t *ly = ref_luma.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            const double r = row[4u * x + 2u] / 255.0;
            const double g = row[4u * x + 1u] / 255.0;
            const double b = row[4u * x + 0u] / 255.0;
            const double y709 = 16.0 + 219.0 * (0.2126 * r + 0.7152 * g + 0.0722 * b);
            ly[x] = static_cast<uint8_t>(std::clamp(std::lround(y709), 16l, 235l));
        }
    }
}

int run_hw_probe(const Options &options, ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context)
{
    pf::win::HwEncoderBackend backend = pf::win::HwEncoderBackend::auto_select;
    if (options.encoder == "nvenc") {
        backend = pf::win::HwEncoderBackend::nvenc;
    } else if (options.encoder == "amf") {
        backend = pf::win::HwEncoderBackend::amf;
    } else if (options.encoder == "vpl") {
        backend = pf::win::HwEncoderBackend::vpl;
    }

    pf::EncoderConfig enc_cfg{};
    enc_cfg.codec = options.pf_codec_id;
    enc_cfg.chroma_444 = options.chroma_444;
    enc_cfg.width = options.width;
    enc_cfg.height = options.height;
    enc_cfg.fps_num = 60;
    enc_cfg.fps_den = 1;
    enc_cfg.bitrate_kbps = static_cast<uint32_t>(options.bitrate_kbps);
    enc_cfg.reference_window = static_cast<uint32_t>(options.refs);

    const double memory_before = gpu_memory_mb(device.Get());
    bool unsupported = false;
    std::string error;
    auto encoder = pf::win::create_hw_encoder(device, enc_cfg, unsupported, error, backend);
    if (!encoder) {
        std::printf("hardware encoder unavailable (%s): %s\n",
                    pf::net::format_name(options.pf_codec_id, options.chroma_444).c_str(), error.c_str());
        return unsupported ? 77 : 1;
    }
    const double memory_encoder = gpu_memory_mb(device.Get());

    auto converter =
        pf::win::VideoConverter::create(device, options.width, options.height, 60, 1, error, encoder->input_format());
    if (!converter) {
        std::printf("VideoConverter failed: %s\n", error.c_str());
        return 1;
    }

    const uint32_t window = std::max<uint32_t>(encoder->reference_window(), 1u);
    HwDecoderBox a;
    HwDecoderBox b;
    a.impl = pf::win::create_hw_decoder(device, options.pf_codec_id, options.chroma_444, window, unsupported, error);
    b.impl = pf::win::create_hw_decoder(device, options.pf_codec_id, options.chroma_444, window, unsupported, error);
    if (!a.impl || !b.impl) {
        std::printf("hardware decoder unavailable (%s): %s\n",
                    pf::net::format_name(options.pf_codec_id, options.chroma_444).c_str(), error.c_str());
        return unsupported ? 77 : 1;
    }

    D3D11_TEXTURE2D_DESC src_td{};
    src_td.Width = options.width;
    src_td.Height = options.height;
    src_td.MipLevels = 1;
    src_td.ArraySize = 1;
    src_td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    src_td.SampleDesc.Count = 1;
    src_td.Usage = D3D11_USAGE_DEFAULT;
    src_td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> src_tex;
    if (FAILED(device->CreateTexture2D(&src_td, nullptr, &src_tex))) {
        std::printf("CreateTexture2D(BGRA source) failed\n");
        return 1;
    }

    std::printf("encoder: %s (%s), %ux%u, reference_window=%u (asked %d), can_recover=%s, decoder=%s\n",
                encoder->name(), pf::net::format_name(options.pf_codec_id, options.chroma_444).c_str(), options.width,
                options.height, encoder->reference_window(), options.refs, encoder->can_recover() ? "yes" : "no",
                a.impl->name());
    std::printf("scenario: mode=%s, decoder B never gets frames %d..%d, recovery frame is %d, last good is %d\n",
                options.mode.c_str(), options.lose_first, options.lose_first + options.lose_count - 1,
                options.lose_first + options.lose_count, options.lose_first - 1);

    std::vector<uint8_t> bgra;
    std::vector<uint8_t> ref_luma;
    const int recovery = options.lose_first + options.lose_count;
    int compared = 0;
    int matched = 0;
    double worst_psnr = 999.0;
    int64_t encode_us = 0;
    int encode_count = 0;
    size_t recovery_bytes = 0;
    size_t normal_bytes = 0;
    int normal_count = 0;

    std::printf("\n  n  type      bytes  ctrl / base                                 A luma PSNR   B vs A (all planes)\n");
    for (int n = 0; n < options.frames; ++n) {
        draw_bgra_frame(static_cast<uint32_t>(n), options.width, options.height, bgra, ref_luma);
        context->UpdateSubresource(src_tex.Get(), 0, nullptr, bgra.data(), options.width * 4u, 0);

        ID3D11Texture2D *enc_in = nullptr;
        if (!encoder->begin_frame(enc_in, error) || !converter->convert(src_tex.Get(), enc_in, error)) {
            std::printf("frame %d: begin/convert failed: %s\n", n, error.c_str());
            return 1;
        }

        pf::FrameRequest req{};
        req.id = static_cast<uint32_t>(n);
        std::string what;
        if (n == recovery) {
            if (options.mode == "idr") {
                req.keyframe = true;
                what = "force IDR";
            } else if (options.mode == "reject") {
                req.recover = true;
                req.last_good = static_cast<uint32_t>(options.lose_first - 1);
                what = "recover from " + std::to_string(req.last_good);
            }
        }

        pf::EncodedFrame encoded{};
        const int64_t started = pf::win::now_us();
        if (!encoder->end_frame(req, encoded, error) || encoded.data.empty()) {
            std::printf("frame %d: end_frame failed: %s\n", n, error.c_str());
            return 1;
        }
        if (n > 0) {
            encode_us += pf::win::now_us() - started;
            ++encode_count;
        }

        if (n == recovery) {
            recovery_bytes = encoded.data.size();
        } else if (n > 2 && !encoded.keyframe) {
            normal_bytes += encoded.data.size();
            ++normal_count;
        }

        error.clear();
        if (!decode_and_read_all_planes(a, device.Get(), context.Get(), encoded.data.data(), encoded.data.size(), n,
                                        options.width, options.height, error)) {
            std::printf("frame %d: decoder A failed: %s\n", n, error.c_str());
            flush_log("A");
            return 1;
        }
        const std::vector<std::string> a_log = std::move(g_log);
        g_log.clear();

        double a_psnr = 0.0;
        if (a.have && a.planes.size() >= ref_luma.size()) {
            std::vector<uint8_t> a_luma(a.planes.begin(),
                                        a.planes.begin() + static_cast<std::ptrdiff_t>(ref_luma.size()));
            a_psnr = psnr(a_luma, ref_luma);
        }

        const bool lost = n >= options.lose_first && n < recovery;
        std::string b_text = "(lost)";
        bool b_failed = false;
        if (!lost) {
            error.clear();
            if (!decode_and_read_all_planes(b, device.Get(), context.Get(), encoded.data.data(), encoded.data.size(),
                                            n, options.width, options.height, error)) {
                b_failed = true;
                b_text = "DECODE FAILED: " + error;
            } else if (!b.have || !a.have) {
                b_text = "no output";
            } else {
                const double value = psnr(b.planes, a.planes);
                if (n >= recovery) {
                    ++compared;
                    matched += value >= 999.0 ? 1 : 0;
                    worst_psnr = std::min(worst_psnr, value);
                }
                char text[48];
                if (value >= 999.0) {
                    std::snprintf(text, sizeof(text), "identical");
                } else {
                    std::snprintf(text, sizeof(text), "DIFFERENT %.1f dB", value);
                }
                b_text = text;
            }
        }
        const std::vector<std::string> b_log = std::move(g_log);
        g_log.clear();

        const bool interesting = options.verbose || n < 2 || !what.empty()
            || (n >= options.lose_first - 1 && n <= recovery + 6) || !a_log.empty() || !b_log.empty()
            || n == options.frames - 1;
        if (interesting) {
            std::string middle = what.empty() ? std::string() : "[" + what + "] ";
            middle += encoded.keyframe ? "base=self" : ("base=" + std::to_string(encoded.base));
            std::printf("%3d  %-8s %6zu  %-42s %6.1f dB     %s\n", n, encoded.keyframe ? "IDR" : "P",
                        encoded.data.size(), middle.c_str(), a_psnr, b_text.c_str());
            for (const std::string &line : a_log) {
                std::printf("        [A] %s\n", line.c_str());
            }
            for (const std::string &line : b_log) {
                std::printf("        [B] %s\n", line.c_str());
            }
        }
        if (b_failed) {
            break;
        }
    }

    std::printf("\nencode time: avg %.2f ms over %d frames (zero-copy D3D11 VRAM input)\n",
                encode_count != 0 ? static_cast<double>(encode_us) / encode_count / 1000.0 : 0.0, encode_count);
    std::printf("gpu memory of this process: %.0f MB before the encoder, %.0f MB right after Init, %.0f MB at the end "
                "(encoder + converter + two decoders)\n",
                memory_before, memory_encoder, gpu_memory_mb(device.Get()));
    std::printf("recovery frame: %zu bytes; other non-IDR frames: avg %zu bytes\n", recovery_bytes,
                normal_count != 0 ? normal_bytes / static_cast<size_t>(normal_count) : 0);
    const bool ok = compared > 0 && matched == compared;
    if (ok) {
        std::printf("RESULT: OK - after the loss, decoder B matched decoder A bit-for-bit on all %d frames\n", compared);
    } else {
        std::printf("RESULT: BROKEN - decoder B matched decoder A on %d of %d frames after the loss (worst %.1f dB)\n",
                    matched, compared, worst_psnr);
    }
    return ok ? 0 : 3;
}

} // namespace

int main(int argc, char *argv[])
{
    SetConsoleOutputCP(CP_UTF8);
    Options options;
    if (!parse_options(argc, argv, options)) {
        usage();
        return 2;
    }
    const bool hevc = options.codec == MFX_CODEC_HEVC;
    pf_set_log_callback(collect_log, nullptr);

    // 默认选驱动第 0 块屏的显卡；若显式传了 --adapter <n> 或指定了跨厂商 --encoder（混合双显卡机器），自动定位对应硬件适配器。
    ComPtr<IDXGIAdapter1> chosen_adapter;
    DXGI_ADAPTER_DESC1 chosen_desc{};
    {
        ComPtr<IDXGIFactory1> dxgi;
        CreateDXGIFactory1(IID_PPV_ARGS(&dxgi));
        const UINT wanted_vendor = (options.encoder == "nvenc") ? 0x10deu
            : (options.encoder == "amf")                        ? 0x1002u
            : (options.encoder == "vpl" || options.encoder == "vpl-raw") ? 0x8086u
                                                                : 0u;
        if (options.adapter_index >= 0 && dxgi) {
            if (dxgi->EnumAdapters1(static_cast<UINT>(options.adapter_index), &chosen_adapter) != S_OK
                || !chosen_adapter) {
                std::printf("DXGI adapter %d not found\n", options.adapter_index);
                return 1;
            }
            chosen_adapter->GetDesc1(&chosen_desc);
        } else {
            pf::win::DesktopOutput output;
            if (pf::win::find_desktop_output(0, output) && output.adapter) {
                output.adapter.As(&chosen_adapter);
                if (chosen_adapter) {
                    chosen_adapter->GetDesc1(&chosen_desc);
                }
            }
            if (wanted_vendor != 0 && (!chosen_adapter || chosen_desc.VendorId != wanted_vendor) && dxgi) {
                for (UINT idx = 0;; ++idx) {
                    ComPtr<IDXGIAdapter1> cand;
                    if (dxgi->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) {
                        break;
                    }
                    DXGI_ADAPTER_DESC1 cd{};
                    if (SUCCEEDED(cand->GetDesc1(&cd)) && (cd.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0
                        && cd.VendorId == wanted_vendor) {
                        chosen_adapter = cand;
                        chosen_desc = cd;
                        break;
                    }
                }
            }
        }
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    HRESULT hr = pf::win::create_device(chosen_adapter.Get(), device, context);
    if (FAILED(hr)) {
        std::printf("D3D11 device: %s\n", pf::win::hresult_string(hr).c_str());
        return 1;
    }
    {
        std::string adapter_name;
        const uint32_t vid = pf::win::get_d3d11_device_vendor_id(device.Get(), &adapter_name);
        std::printf("adapter: %s (vendor=0x%04x)\n", adapter_name.c_str(), vid);
    }

    const bool need_vpl_raw = (options.encoder == "vpl-raw") || (options.mode == "prefer")
        || (options.mode == "prefer+reject") || (options.mode == "ltr") || (options.order_offset != 0);
    if (!need_vpl_raw) {
        return run_hw_probe(options, device, context);
    }

    mfxLoader loader = MFXLoad();
    if (loader == nullptr) {
        std::printf("MFXLoad failed\n");
        return 1;
    }
    set_filter_u32(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    set_filter_u32(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    set_filter_u32(loader, "mfxImplDescription.VendorID", 0x8086);
    mfxSession session = nullptr;
    mfxStatus status = MFXCreateSession(loader, 0, &session);
    if (status != MFX_ERR_NONE) {
        std::printf("no Intel VPL hardware runtime: %s\n", status_string(status).c_str());
        return 77;
    }
    status = MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device.Get());
    if (status != MFX_ERR_NONE) {
        std::printf("SetHandle: %s\n", status_string(status).c_str());
        return 1;
    }

    // 和产品里的编码器同一套设置（core/src/win/vpl_encoder.cpp），只多了参考帧相关的几项。
    // 输入走系统内存：这里关心的是参考帧怎么选，和画面从哪来无关。
    mfxVideoParam par{};
    par.AsyncDepth = 1;
    par.IOPattern = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
    par.mfx.CodecId = options.codec;
    par.mfx.CodecProfile = static_cast<mfxU16>(hevc ? MFX_PROFILE_HEVC_MAIN : MFX_PROFILE_AVC_HIGH);
    par.mfx.LowPower = static_cast<mfxU16>(options.low_power ? MFX_CODINGOPTION_ON : MFX_CODINGOPTION_OFF);
    par.mfx.TargetUsage = static_cast<mfxU16>(options.tu);
    par.mfx.GopRefDist = 1;
    par.mfx.GopPicSize = 0xffff;
    par.mfx.IdrInterval = hevc ? 1 : 0;
    par.mfx.NumRefFrame = static_cast<mfxU16>(options.refs);
    par.mfx.RateControlMethod = MFX_RATECONTROL_VBR;
    par.mfx.TargetKbps = static_cast<mfxU16>(options.bitrate_kbps);
    par.mfx.MaxKbps = par.mfx.TargetKbps;
    par.mfx.FrameInfo.FourCC = MFX_FOURCC_NV12;
    par.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
    par.mfx.FrameInfo.BitDepthLuma = 8;
    par.mfx.FrameInfo.BitDepthChroma = 8;
    par.mfx.FrameInfo.Width = static_cast<mfxU16>((options.width + 15) & ~15u);
    par.mfx.FrameInfo.Height = static_cast<mfxU16>((options.height + 15) & ~15u);
    par.mfx.FrameInfo.CropW = static_cast<mfxU16>(options.width);
    par.mfx.FrameInfo.CropH = static_cast<mfxU16>(options.height);
    par.mfx.FrameInfo.FrameRateExtN = 60;
    par.mfx.FrameInfo.FrameRateExtD = 1;
    par.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
    par.mfx.FrameInfo.AspectRatioW = 1;
    par.mfx.FrameInfo.AspectRatioH = 1;

    mfxExtCodingOption option{};
    option.Header.BufferId = MFX_EXTBUFF_CODING_OPTION;
    option.Header.BufferSz = sizeof(option);
    option.NalHrdConformance = MFX_CODINGOPTION_OFF;
    option.VuiNalHrdParameters = MFX_CODINGOPTION_OFF;

    mfxExtCodingOption3 option3{};
    option3.Header.BufferId = MFX_EXTBUFF_CODING_OPTION3;
    option3.Header.BufferSz = sizeof(option3);
    option3.ScenarioInfo = MFX_SCENARIO_DISPLAY_REMOTING;
    option3.LowDelayBRC = MFX_CODINGOPTION_ON;
    option3.PRefType = static_cast<mfxU16>(options.pref);
    if (options.active > 0) {
        for (mfxU16 &value : option3.NumRefActiveP) {
            value = static_cast<mfxU16>(options.active);
        }
    }
    if (options.gpb != 0) {
        option3.GPB = static_cast<mfxU16>(options.gpb == 1 ? MFX_CODINGOPTION_ON : MFX_CODINGOPTION_OFF);
    }

    mfxExtBuffer *buffers[] = {&option.Header, &option3.Header};
    par.ExtParam = buffers;
    par.NumExtParam = static_cast<mfxU16>(std::size(buffers));

    const double memory_before = gpu_memory_mb(device.Get());
    status = MFXVideoENCODE_Init(session, &par);
    if (status < MFX_ERR_NONE) {
        std::printf("MFXVideoENCODE_Init: %s\n", status_string(status).c_str());
        return 1;
    }
    const mfxStatus init_status = status;

    mfxExtCodingOption2 actual2{};
    actual2.Header.BufferId = MFX_EXTBUFF_CODING_OPTION2;
    actual2.Header.BufferSz = sizeof(actual2);
    mfxExtCodingOption3 actual3{};
    actual3.Header.BufferId = MFX_EXTBUFF_CODING_OPTION3;
    actual3.Header.BufferSz = sizeof(actual3);
    mfxExtBuffer *actual_buffers[] = {&actual2.Header, &actual3.Header};
    mfxVideoParam actual{};
    actual.ExtParam = actual_buffers;
    actual.NumExtParam = static_cast<mfxU16>(std::size(actual_buffers));
    status = MFXVideoENCODE_GetVideoParam(session, &actual);
    if (status < MFX_ERR_NONE) {
        std::printf("GetVideoParam: %s\n", status_string(status).c_str());
        return 1;
    }
    std::printf("encoder: %s %ux%u, Init %d, LowPower=%s TU=%u level=%u NumRefFrame=%u (asked %d) "
                "NumRefActiveP=%u PRefType=%u GPB=%s AdaptiveLTR=%s AdaptiveRef=%s IntRefType=%u\n",
                hevc ? "HEVC" : "H.264", options.width, options.height, static_cast<int>(init_status),
                onoff(actual.mfx.LowPower), actual.mfx.TargetUsage, actual.mfx.CodecLevel, actual.mfx.NumRefFrame,
                options.refs, actual3.NumRefActiveP[0], actual3.PRefType, onoff(actual3.GPB),
                onoff(actual3.AdaptiveLTR), onoff(actual3.AdaptiveRef), actual2.IntRefType);
    std::printf("scenario: mode=%s, decoder B never gets frames %d..%d, recovery frame is %d, last good is %d%s\n",
                options.mode.c_str(), options.lose_first, options.lose_first + options.lose_count - 1,
                options.lose_first + options.lose_count, options.lose_first - 1,
                options.order_offset != 0 ? " (FrameOrder offset in effect)" : "");

    const size_t multiplier = actual.mfx.BRCParamMultiplier != 0 ? actual.mfx.BRCParamMultiplier : 1;
    std::vector<mfxU8> buffer(std::max<size_t>(static_cast<size_t>(actual.mfx.BufferSizeInKB) * multiplier * 1000,
                                               static_cast<size_t>(options.width) * options.height * 2));
    mfxBitstream bitstream{};
    bitstream.Data = buffer.data();
    bitstream.MaxLength = static_cast<mfxU32>(buffer.size());

    mfxExtAVCEncodedFrameInfo info{};
    mfxExtBuffer *info_buffers[] = {&info.Header};

    // 编码器刚建好、解码器还没建时量一次：和 Init 之前的差就是编码器一上来占的（主要是它的参考帧）。
    const double memory_encoder = gpu_memory_mb(device.Get());

    const pf_codec codec = hevc ? PF_CODEC_HEVC : PF_CODEC_H264;
    Decoder a;
    Decoder b;
    bool unsupported = false;
    std::string error;
    // 解码器的帧池按参考帧窗口留（和产品里一样）。
    const uint32_t window = static_cast<uint32_t>(std::max(options.refs, 1));
    a.impl = pf::win::D3D11vaDecoder::create(device, codec, window, unsupported, error);
    b.impl = pf::win::D3D11vaDecoder::create(device, codec, window, unsupported, error);
    if (!a.impl || !b.impl) {
        std::printf("decoder: %s\n", error.c_str());
        return unsupported ? 77 : 1;
    }

    std::vector<uint8_t> luma;
    std::vector<uint8_t> chroma;
    const int recovery = options.lose_first + options.lose_count;
    int compared = 0;
    int matched = 0;
    double worst_psnr = 999.0;
    int64_t encode_us = 0;
    int encode_count = 0;
    size_t recovery_bytes = 0;
    size_t normal_bytes = 0;
    int normal_count = 0;
    bool info_supported = options.info;

    std::printf("\n  n  type      bytes  ctrl / refs used (L0)                      A vs source   B vs A\n");
    for (int n = 0; n < options.frames; ++n) {
        draw_frame(static_cast<uint32_t>(n), options.width, options.height, luma, chroma);

        mfxFrameSurface1 *surface = nullptr;
        status = MFXMemory_GetSurfaceForEncode(session, &surface);
        if (status != MFX_ERR_NONE || surface == nullptr) {
            std::printf("GetSurfaceForEncode: %s\n", status_string(status).c_str());
            return 1;
        }
        status = surface->FrameInterface->Map(surface, MFX_MAP_WRITE);
        if (status != MFX_ERR_NONE) {
            std::printf("Map: %s\n", status_string(status).c_str());
            return 1;
        }
        for (uint32_t y = 0; y < options.height; ++y) {
            std::memcpy(surface->Data.Y + static_cast<size_t>(y) * surface->Data.Pitch,
                        luma.data() + static_cast<size_t>(y) * options.width, options.width);
        }
        for (uint32_t y = 0; y < options.height / 2; ++y) {
            std::memcpy(surface->Data.UV + static_cast<size_t>(y) * surface->Data.Pitch,
                        chroma.data() + static_cast<size_t>(y) * options.width, options.width);
        }
        surface->FrameInterface->Unmap(surface);
        surface->Data.FrameOrder = static_cast<mfxU32>(n + options.order_offset);
        surface->Data.TimeStamp = static_cast<mfxU64>(n) * 1500;

        mfxExtAVCRefListCtrl list;
        bool force_idr = false;
        const std::string what = fill_list_control(options, n, list, force_idr);
        mfxExtBuffer *control_buffers[] = {&list.Header};
        mfxEncodeCtrl control{};
        if (force_idr) {
            control.FrameType = MFX_FRAMETYPE_I | MFX_FRAMETYPE_REF | MFX_FRAMETYPE_IDR;
        } else {
            control.ExtParam = control_buffers;
            control.NumExtParam = 1;
        }

        if (info_supported) {
            info = {};
            info.Header.BufferId = MFX_EXTBUFF_ENCODED_FRAME_INFO;
            info.Header.BufferSz = sizeof(info);
            info.FrameOrder = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
            for (auto &entry : info.UsedRefListL0) {
                entry.FrameOrder = static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN);
            }
            bitstream.ExtParam = info_buffers;
            bitstream.NumExtParam = 1;
        } else {
            bitstream.ExtParam = nullptr;
            bitstream.NumExtParam = 0;
        }
        bitstream.DataOffset = 0;
        bitstream.DataLength = 0;

        const int64_t started = pf::win::now_us();
        mfxSyncPoint sync = nullptr;
        for (int attempt = 0; attempt < 1000; ++attempt) {
            status = MFXVideoENCODE_EncodeFrameAsync(session, what.empty() ? nullptr : &control, surface, &bitstream,
                                                     &sync);
            if (status != MFX_WRN_DEVICE_BUSY) {
                break;
            }
            Sleep(1);
        }
        if (status < MFX_ERR_NONE && info_supported && n == 0) {
            // 这个运行时不认 mfxExtAVCEncodedFrameInfo：不要它再来一次。
            std::printf("(EncodeFrameAsync with mfxExtAVCEncodedFrameInfo: %s; retrying without it)\n",
                        status_string(status).c_str());
            info_supported = false;
            bitstream.ExtParam = nullptr;
            bitstream.NumExtParam = 0;
            status = MFXVideoENCODE_EncodeFrameAsync(session, what.empty() ? nullptr : &control, surface, &bitstream,
                                                     &sync);
        }
        surface->FrameInterface->Release(surface);
        if (status < MFX_ERR_NONE || sync == nullptr) {
            std::printf("frame %d: EncodeFrameAsync: %s%s\n", n, status_string(status).c_str(),
                        what.empty() ? "" : (" (ctrl: " + what + ")").c_str());
            return 1;
        }
        const mfxStatus encode_status = status;
        status = MFXVideoCORE_SyncOperation(session, sync, 5000);
        if (status != MFX_ERR_NONE) {
            std::printf("frame %d: SyncOperation: %s\n", n, status_string(status).c_str());
            return 1;
        }
        if (n > 0) {
            encode_us += pf::win::now_us() - started;
            ++encode_count;
        }

        const uint8_t *data = bitstream.Data + bitstream.DataOffset;
        const size_t size = bitstream.DataLength;
        if (n == recovery) {
            recovery_bytes = size;
        } else if (n > 2 && (bitstream.FrameType & MFX_FRAMETYPE_IDR) == 0) {
            normal_bytes += size;
            ++normal_count;
        }

        std::string refs;
        if (info_supported) {
            for (const auto &entry : info.UsedRefListL0) {
                if (entry.FrameOrder == static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN)) {
                    break;
                }
                refs += (refs.empty() ? "" : ",") + std::to_string(static_cast<int>(entry.FrameOrder) - options.order_offset);
                if (entry.LongTermIdx != MFX_LONGTERM_IDX_NO_IDX && entry.LongTermIdx != 0) {
                    refs += "(lt" + std::to_string(entry.LongTermIdx) + ")";
                }
            }
            if (refs.empty()) {
                refs = "-";
            }
            if (info.FrameOrder == static_cast<mfxU32>(MFX_FRAMEORDER_UNKNOWN)) {
                refs = "(not reported)";
            }
        }

        // 解码器 A：每帧都收。
        error.clear();
        if (!decode_and_read(a, device.Get(), context.Get(), data, size, n, options.width, options.height, error)) {
            std::printf("frame %d: decoder A failed: %s\n", n, error.c_str());
            flush_log("A");
            return 1;
        }
        const std::string a_note = error;
        const std::vector<std::string> a_log = std::move(g_log);
        g_log.clear();
        const double a_psnr = a.have ? psnr(a.luma, luma) : 0.0;

        // 解码器 B：丢掉的那几帧不给它。
        const bool lost = n >= options.lose_first && n < recovery;
        std::string b_text = "(lost)";
        std::string b_note;
        bool b_failed = false;
        if (!lost) {
            error.clear();
            if (!decode_and_read(b, device.Get(), context.Get(), data, size, n, options.width, options.height,
                                 error)) {
                b_failed = true;
                b_text = "DECODE FAILED: " + error;
            } else if (!b.have || !a.have) {
                b_text = "no output";
                b_note = error;
            } else {
                b_note = error;
                const double value = psnr(b.luma, a.luma);
                if (n >= recovery) {
                    ++compared;
                    matched += value >= 999.0 ? 1 : 0;
                    worst_psnr = std::min(worst_psnr, value);
                }
                char text[48];
                if (value >= 999.0) {
                    std::snprintf(text, sizeof(text), "identical");
                } else {
                    std::snprintf(text, sizeof(text), "DIFFERENT %.1f dB", value);
                }
                b_text = text;
            }
        }
        const std::vector<std::string> b_log = std::move(g_log);
        g_log.clear();

        const bool interesting = options.verbose || n < 2 || !what.empty() || (n >= options.lose_first - 1 && n <= recovery + options.refs + 2)
            || !a_log.empty() || !b_log.empty() || n == options.frames - 1 || encode_status != MFX_ERR_NONE;
        if (interesting) {
            std::string middle = what.empty() ? std::string() : "[" + what + "] ";
            middle += refs;
            std::printf("%3d  %-8s %6zu  %-42s %6.1f dB     %s%s\n", n, frame_type_string(bitstream.FrameType).c_str(),
                        size, middle.c_str(), a_psnr, b_text.c_str(),
                        encode_status != MFX_ERR_NONE ? ("  (EncodeFrameAsync " + status_string(encode_status) + ")").c_str() : "");
            if (!a_note.empty()) {
                std::printf("        [A] %s\n", a_note.c_str());
            }
            for (const std::string &line : a_log) {
                std::printf("        [A] %s\n", line.c_str());
            }
            if (!b_note.empty()) {
                std::printf("        [B] %s\n", b_note.c_str());
            }
            for (const std::string &line : b_log) {
                std::printf("        [B] %s\n", line.c_str());
            }
        }
        if (b_failed) {
            break;
        }
    }

    std::printf("\nencode time: avg %.2f ms over %d frames (system-memory input; only comparable between runs of this tool)\n",
                encode_count != 0 ? static_cast<double>(encode_us) / encode_count / 1000.0 : 0.0, encode_count);
    std::printf("gpu memory of this process: %.0f MB before the encoder, %.0f MB right after Init, %.0f MB at the end "
                "(encoder + two decoders)\n",
                memory_before, memory_encoder, gpu_memory_mb(device.Get()));
    std::printf("recovery frame: %zu bytes; other non-IDR frames: avg %zu bytes\n", recovery_bytes,
                normal_count != 0 ? normal_bytes / static_cast<size_t>(normal_count) : 0);
    const bool ok = compared > 0 && matched == compared;
    if (ok) {
        std::printf("RESULT: OK - after the loss, decoder B matched decoder A on all %d frames\n", compared);
    } else {
        std::printf("RESULT: BROKEN - decoder B matched decoder A on %d of %d frames after the loss (worst %.1f dB)\n",
                    matched, compared, worst_psnr);
    }

    a.impl.reset();
    b.impl.reset();
    MFXVideoENCODE_Close(session);
    MFXClose(session);
    MFXUnload(loader);
    return ok ? 0 : 3;
}
