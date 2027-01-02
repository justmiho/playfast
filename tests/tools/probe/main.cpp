// playfast-probe
//
// 回答"这台机器上能做什么"：
//   1. 有哪些显卡适配器和输出，哪些输出能用 Desktop Duplication 抓，Video Processor 支持哪些色彩格式。
//   2. 每个适配器的 D3D11VA 能硬解哪些格式（解码 4:2:0 走 libavcodec + D3D11VA）。
//   3. Intel VPL：找到了哪些硬件运行时，声称能编解码哪些格式，并逐个实际编一帧验证。
//   4. NVIDIA NVENC + NVDEC：在每块 NVIDIA 适配器上查询 NVENC 支持的 codec / profile / 输入纹理格式 /
//      参考帧失效与 LTR 能力，并实际用 D3D11 显存纹理（NV12 / AYUV / BGRA）各编一帧；同时查询 NVDEC
//      硬解能力（含 HEVC 4:4:4）与 CUDA-D3D11 纹理互操作支持。
//   5. AMD AMF：在每块 AMD 适配器上查询 AMF 运行时版本、H.264 / HEVC / AV1 硬编能力（含 LTR 槽位与输入格式）
//      并实测 D3D11 NV12 显存零拷贝编一帧，同时查询 UVD/VCN 原生硬解能力与显存零拷贝解码验证。
//
// 只做查询与一次性内存/显存试编，不改任何系统状态。输出是给人看的文本。

#include <initguid.h>

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <vpl/mfx.h>

#define FFNV_LOAD_FUNC(path) LoadLibraryExA((path), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
#define FFNV_SYM_FUNC(lib, sym) GetProcAddress((lib), (sym))
#define FFNV_FREE_FUNC(lib) FreeLibrary((lib))
#define FFNV_LOG_FUNC(logctx, msg, ...) ((void)(logctx))
#define FFNV_DEBUG_LOG_FUNC(logctx, msg, ...) ((void)(logctx))
#include <ffnvcodec/dynlink_loader.h>

#ifdef _MSC_VER
#  pragma warning(push)
#  pragma warning(disable : 4100 4263 4264)
#endif
#include <AMF/components/ComponentCaps.h>
#include <AMF/components/VideoDecoderUVD.h>
#include <AMF/components/VideoEncoderAV1.h>
#include <AMF/components/VideoEncoderHEVC.h>
#include <AMF/components/VideoEncoderVCE.h>
#include <AMF/core/Factory.h>
#ifdef _MSC_VER
#  pragma warning(pop)
#endif

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t kTestWidth = 1920;
constexpr uint32_t kTestHeight = 1080;

std::string narrow(const wchar_t *text)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

std::string guid_string(const GUID &g)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
                  static_cast<unsigned long>(g.Data1), g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2],
                  g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return buf;
}

std::string fourcc_string(mfxU32 fourcc)
{
    std::string out;
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((fourcc >> (8 * i)) & 0xff);
        if (c != '\0') {
            out.push_back(c >= 32 && c < 127 ? c : '?');
        }
    }
    return out;
}

const char *vendor_name(UINT vendor_id)
{
    switch (vendor_id) {
    case 0x8086:
        return "Intel";
    case 0x10de:
        return "NVIDIA";
    case 0x1002:
        return "AMD";
    case 0x1414:
        return "Microsoft";
    default:
        return "other";
    }
}

struct AdapterEntry {
    UINT index = 0;
    DXGI_ADAPTER_DESC1 desc{};
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
};

// ---------------------------------------------------------------- DXGI / D3D11

// Intel D3D11VA HEVC RExt 4:4:4 vendor GUIDs（参考 Intel media-driver DXVA 定义）
constexpr GUID kIntelHevcVldMain444 = {0x4008018f, 0xf537, 0x4b36, {0x98, 0xcf, 0x61, 0xaf, 0x8a, 0x2c, 0x1a, 0x33}};
constexpr GUID kIntelHevcVldMain444_10 = {
    0x0d4558a2, 0x74ae, 0x4b4a, {0x9f, 0xd6, 0x5c, 0x2a, 0x41, 0x60, 0x72, 0x05}};

struct KnownDecoderProfile {
    const GUID *guid;
    const char *name;
};

const KnownDecoderProfile kDecoderProfiles[] = {
    {&D3D11_DECODER_PROFILE_H264_VLD_NOFGT, "H.264"},
    {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, "HEVC Main"},
    {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10, "HEVC Main10"},
    {&kIntelHevcVldMain444, "HEVC Main 4:4:4 (Intel)"},
    {&kIntelHevcVldMain444_10, "HEVC 4:4:4 10b (Intel)"},
    {&D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0, "VP9 Profile0"},
    {&D3D11_DECODER_PROFILE_VP9_VLD_10BIT_PROFILE2, "VP9 Profile2 10bit"},
    {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0, "AV1 Profile0"},
    {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE1, "AV1 Profile1 (4:4:4)"},
    {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE2, "AV1 Profile2"},
};

void print_decoder_profiles(ID3D11Device *device)
{
    ComPtr<ID3D11VideoDevice> video;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video)))) {
        std::printf("    D3D11VA decode: no ID3D11VideoDevice\n");
        return;
    }

    const UINT count = video->GetVideoDecoderProfileCount();
    std::vector<GUID> profiles;
    for (UINT i = 0; i < count; ++i) {
        GUID guid{};
        if (SUCCEEDED(video->GetVideoDecoderProfile(i, &guid))) {
            profiles.push_back(guid);
        }
    }

    std::printf("    D3D11VA decode (%u profiles reported):\n", count);
    size_t known = 0;
    for (const KnownDecoderProfile &entry : kDecoderProfiles) {
        const bool present = std::find(profiles.begin(), profiles.end(), *entry.guid) != profiles.end();
        if (!present) {
            std::printf("      %-24s no\n", entry.name);
            continue;
        }
        ++known;
        BOOL nv12 = FALSE;
        BOOL p010 = FALSE;
        BOOL ayuv = FALSE;
        BOOL y410 = FALSE;
        video->CheckVideoDecoderFormat(entry.guid, DXGI_FORMAT_NV12, &nv12);
        video->CheckVideoDecoderFormat(entry.guid, DXGI_FORMAT_P010, &p010);
        video->CheckVideoDecoderFormat(entry.guid, DXGI_FORMAT_AYUV, &ayuv);
        video->CheckVideoDecoderFormat(entry.guid, DXGI_FORMAT_Y410, &y410);
        std::printf("      %-24s yes  output:%s%s%s%s\n", entry.name, nv12 ? " NV12" : "", p010 ? " P010" : "",
                    ayuv ? " AYUV" : "", y410 ? " Y410" : "");
    }

    // 检查其余未知 GUID 是否有支持 AYUV / Y410 输出的（排查厂商私有 4:4:4 D3D11VA profile）。
    size_t ayuv_unknown = 0;
    for (const GUID &g : profiles) {
        bool already = false;
        for (const KnownDecoderProfile &entry : kDecoderProfiles) {
            if (IsEqualGUID(g, *entry.guid)) {
                already = true;
                break;
            }
        }
        if (already) {
            continue;
        }
        BOOL ayuv = FALSE;
        BOOL y410 = FALSE;
        video->CheckVideoDecoderFormat(&g, DXGI_FORMAT_AYUV, &ayuv);
        video->CheckVideoDecoderFormat(&g, DXGI_FORMAT_Y410, &y410);
        if (ayuv || y410) {
            ++ayuv_unknown;
            std::printf("      vendor profile %s  output:%s%s\n", guid_string(g).c_str(), ayuv ? " AYUV" : "",
                        y410 ? " Y410" : "");
        }
    }
    std::printf("      (%zu other profiles not in the table above%s)\n", profiles.size() - known,
                ayuv_unknown == 0 ? ", none output AYUV/Y410" : "");
}

void print_video_processor_formats(ID3D11Device *device)
{
    ComPtr<ID3D11VideoDevice> video;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video)))) {
        return;
    }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = {60, 1};
    content.InputWidth = kTestWidth;
    content.InputHeight = kTestHeight;
    content.OutputFrameRate = {60, 1};
    content.OutputWidth = kTestWidth;
    content.OutputHeight = kTestHeight;
    content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    if (FAILED(video->CreateVideoProcessorEnumerator(&content, &enumerator))) {
        std::printf("    D3D11 VideoProcessor: CreateVideoProcessorEnumerator failed\n");
        return;
    }

    struct FmtCheck {
        DXGI_FORMAT fmt;
        const char *name;
    };
    const FmtCheck checks[] = {
        {DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA"},
        {DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA"},
        {DXGI_FORMAT_NV12, "NV12"},
        {DXGI_FORMAT_P010, "P010"},
        {DXGI_FORMAT_AYUV, "AYUV"},
        {DXGI_FORMAT_Y410, "Y410"},
    };
    std::string in_list;
    std::string out_list;
    for (const FmtCheck &c : checks) {
        UINT flags = 0;
        if (SUCCEEDED(enumerator->CheckVideoProcessorFormat(c.fmt, &flags))) {
            if ((flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0) {
                in_list += std::string(" ") + c.name;
            }
            if ((flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0) {
                out_list += std::string(" ") + c.name;
            }
        }
    }
    UINT ayuv_tex_support = 0;
    device->CheckFormatSupport(DXGI_FORMAT_AYUV, &ayuv_tex_support);
    std::printf("    D3D11 VideoProcessor: input=[%s ] output=[%s ] (AYUV Texture2D support=0x%x)\n", in_list.c_str(),
                out_list.c_str(), ayuv_tex_support);
}

void print_outputs(IDXGIAdapter1 *adapter, ID3D11Device *device)
{
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIOutput> output;
        if (adapter->EnumOutputs(index, &output) == DXGI_ERROR_NOT_FOUND) {
            if (index == 0) {
                std::printf("    outputs: none\n");
            }
            break;
        }

        DXGI_OUTPUT_DESC desc{};
        output->GetDesc(&desc);
        const RECT &rect = desc.DesktopCoordinates;
        std::printf("    output %u: %s  %ldx%ld at (%ld,%ld)  attached=%d rotation=%d\n", index,
                    narrow(desc.DeviceName).c_str(), rect.right - rect.left, rect.bottom - rect.top, rect.left,
                    rect.top, desc.AttachedToDesktop, static_cast<int>(desc.Rotation));

        if (device == nullptr) {
            continue;
        }
        ComPtr<IDXGIOutput1> output1;
        if (FAILED(output.As(&output1))) {
            continue;
        }
        ComPtr<IDXGIOutputDuplication> duplication;
        const HRESULT hr = output1->DuplicateOutput(device, &duplication);
        if (FAILED(hr)) {
            std::printf("      DuplicateOutput: FAILED hr=0x%08lx%s\n", static_cast<unsigned long>(hr),
                        hr == E_ACCESSDENIED ? " (E_ACCESSDENIED: secure/locked desktop or restricted session)" : "");
            continue;
        }
        DXGI_OUTDUPL_DESC dupl{};
        duplication->GetDesc(&dupl);
        std::printf("      DuplicateOutput: ok  %ux%u @ %u/%u Hz  dxgi_format=%d  image_in_system_memory=%d\n",
                    dupl.ModeDesc.Width, dupl.ModeDesc.Height, dupl.ModeDesc.RefreshRate.Numerator,
                    dupl.ModeDesc.RefreshRate.Denominator, static_cast<int>(dupl.ModeDesc.Format),
                    dupl.DesktopImageInSystemMemory);
    }
}

std::vector<AdapterEntry> probe_adapters()
{
    std::printf("== Display adapters (DXGI) ==\n");
    std::vector<AdapterEntry> entries;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        std::printf("CreateDXGIFactory1 failed\n");
        return entries;
    }

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }

        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
        std::printf("\nadapter %u: %s\n", index, narrow(desc.Description).c_str());
        std::printf("    vendor=0x%04x (%s) device=0x%04x luid=%08lx:%08lx software=%d\n", desc.VendorId,
                    vendor_name(desc.VendorId), desc.DeviceId, static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                    static_cast<unsigned long>(desc.AdapterLuid.LowPart), software);
        std::printf("    dedicated_video=%lluMB shared=%lluMB\n",
                    static_cast<unsigned long long>(desc.DedicatedVideoMemory >> 20),
                    static_cast<unsigned long long>(desc.SharedSystemMemory >> 20));

        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL level{};
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        const HRESULT hr = D3D11CreateDevice(
            adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
            D3D11_SDK_VERSION, &device, &level, &context);
        if (FAILED(hr)) {
            std::printf("    D3D11CreateDevice(VIDEO_SUPPORT): FAILED hr=0x%08lx\n", static_cast<unsigned long>(hr));
        } else {
            ComPtr<ID3D11Multithread> mt;
            if (SUCCEEDED(context.As(&mt))) {
                mt->SetMultithreadProtected(TRUE);
            }
            std::printf("    D3D11 feature level: 0x%04x\n", static_cast<unsigned>(level));
            if (!software) {
                print_decoder_profiles(device.Get());
                print_video_processor_formats(device.Get());
            }
        }
        print_outputs(adapter.Get(), device.Get());
        if (!software && device) {
            entries.push_back({index, desc, adapter, device});
        }
    }
    return entries;
}

// ---------------------------------------------------------------- Intel VPL

const char *status_name(mfxStatus status)
{
    switch (status) {
    case MFX_ERR_NONE:
        return "ok";
    case MFX_ERR_UNSUPPORTED:
        return "ERR_UNSUPPORTED";
    case MFX_ERR_INVALID_VIDEO_PARAM:
        return "ERR_INVALID_VIDEO_PARAM";
    case MFX_ERR_INCOMPATIBLE_VIDEO_PARAM:
        return "ERR_INCOMPATIBLE_VIDEO_PARAM";
    case MFX_ERR_DEVICE_FAILED:
        return "ERR_DEVICE_FAILED";
    case MFX_ERR_NOT_FOUND:
        return "ERR_NOT_FOUND";
    case MFX_ERR_MEMORY_ALLOC:
        return "ERR_MEMORY_ALLOC";
    case MFX_ERR_NOT_ENOUGH_BUFFER:
        return "ERR_NOT_ENOUGH_BUFFER";
    case MFX_ERR_MORE_DATA:
        return "ERR_MORE_DATA";
    case MFX_ERR_NOT_INITIALIZED:
        return "ERR_NOT_INITIALIZED";
    case MFX_ERR_NULL_PTR:
        return "ERR_NULL_PTR";
    case MFX_ERR_UNKNOWN:
        return "ERR_UNKNOWN";
    case MFX_WRN_INCOMPATIBLE_VIDEO_PARAM:
        return "WRN_INCOMPATIBLE_VIDEO_PARAM";
    case MFX_WRN_PARTIAL_ACCELERATION:
        return "WRN_PARTIAL_ACCELERATION";
    case MFX_WRN_DEVICE_BUSY:
        return "WRN_DEVICE_BUSY";
    default:
        return "?";
    }
}

std::string status_string(mfxStatus status)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%s(%d)", status_name(status), static_cast<int>(status));
    return buffer;
}

const char *accel_name(mfxAccelerationMode mode)
{
    switch (mode) {
    case MFX_ACCEL_MODE_NA:
        return "none";
    case MFX_ACCEL_MODE_VIA_D3D9:
        return "D3D9";
    case MFX_ACCEL_MODE_VIA_D3D11:
        return "D3D11";
    case MFX_ACCEL_MODE_VIA_VAAPI:
        return "VAAPI";
    default:
        return "other";
    }
}

template <typename Codec>
void print_codec_summary(const Codec &codec)
{
    std::vector<mfxU32> formats;
    mfxU32 max_width = 0;
    mfxU32 max_height = 0;
    std::string profiles;
    for (mfxU16 p = 0; p < codec.NumProfiles; ++p) {
        const auto &profile = codec.Profiles[p];
        profiles += (profiles.empty() ? "" : ",") + std::to_string(profile.Profile);
        for (mfxU16 m = 0; m < profile.NumMemTypes; ++m) {
            const auto &mem = profile.MemDesc[m];
            max_width = std::max(max_width, mem.Width.Max);
            max_height = std::max(max_height, mem.Height.Max);
            for (mfxU16 c = 0; c < mem.NumColorFormats; ++c) {
                if (std::find(formats.begin(), formats.end(), mem.ColorFormats[c]) == formats.end()) {
                    formats.push_back(mem.ColorFormats[c]);
                }
            }
        }
    }
    std::string format_list;
    for (const mfxU32 format : formats) {
        format_list += " " + fourcc_string(format);
    }
    std::printf("      %-5s max_level=%-4u max=%ux%u profiles=[%s] formats:%s\n", fourcc_string(codec.CodecID).c_str(),
                codec.MaxcodecLevel, max_width, max_height, profiles.c_str(), format_list.c_str());
}

struct EncodeCase {
    const char *name;
    mfxU32 codec;
    mfxU32 fourcc;
    mfxU16 chroma;
    mfxU16 bit_depth;
};

const EncodeCase kEncodeCases[] = {
    {"H.264 4:2:0 8bit", MFX_CODEC_AVC, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420, 8},
    {"HEVC  4:2:0 8bit", MFX_CODEC_HEVC, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420, 8},
    {"HEVC  4:2:0 10bit", MFX_CODEC_HEVC, MFX_FOURCC_P010, MFX_CHROMAFORMAT_YUV420, 10},
    {"HEVC  4:4:4 8bit", MFX_CODEC_HEVC, MFX_FOURCC_AYUV, MFX_CHROMAFORMAT_YUV444, 8},
    {"HEVC  4:4:4 10bit", MFX_CODEC_HEVC, MFX_FOURCC_Y410, MFX_CHROMAFORMAT_YUV444, 10},
    {"VP9   4:2:0 8bit", MFX_CODEC_VP9, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420, 8},
    {"VP9   4:4:4 8bit", MFX_CODEC_VP9, MFX_FOURCC_AYUV, MFX_CHROMAFORMAT_YUV444, 8},
    {"AV1   4:2:0 8bit", MFX_CODEC_AV1, MFX_FOURCC_NV12, MFX_CHROMAFORMAT_YUV420, 8},
    {"AV1   4:2:0 10bit", MFX_CODEC_AV1, MFX_FOURCC_P010, MFX_CHROMAFORMAT_YUV420, 10},
};

mfxVideoParam make_encode_param(const EncodeCase &test, mfxU16 low_power)
{
    mfxVideoParam par{};
    par.AsyncDepth = 1;
    par.IOPattern = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
    par.mfx.CodecId = test.codec;
    par.mfx.LowPower = low_power;
    par.mfx.TargetUsage = MFX_TARGETUSAGE_BALANCED;
    par.mfx.RateControlMethod = MFX_RATECONTROL_CBR;
    par.mfx.TargetKbps = 10000;
    par.mfx.MaxKbps = 10000;
    par.mfx.GopRefDist = 1;
    par.mfx.GopPicSize = 0xffff;
    par.mfx.NumRefFrame = 1;
    par.mfx.FrameInfo.FourCC = test.fourcc;
    par.mfx.FrameInfo.ChromaFormat = test.chroma;
    par.mfx.FrameInfo.BitDepthLuma = test.bit_depth;
    par.mfx.FrameInfo.BitDepthChroma = test.bit_depth;
    par.mfx.FrameInfo.Shift = test.fourcc == MFX_FOURCC_P010 ? 1 : 0;
    par.mfx.FrameInfo.Width = static_cast<mfxU16>((kTestWidth + 15u) & ~15u);
    par.mfx.FrameInfo.Height = static_cast<mfxU16>((kTestHeight + 15u) & ~15u);
    par.mfx.FrameInfo.CropW = static_cast<mfxU16>(kTestWidth);
    par.mfx.FrameInfo.CropH = static_cast<mfxU16>(kTestHeight);
    par.mfx.FrameInfo.FrameRateExtN = 60;
    par.mfx.FrameInfo.FrameRateExtD = 1;
    par.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
    return par;
}

std::string try_encode_vpl(mfxSession session, const EncodeCase &test, mfxU16 low_power, bool &ok)
{
    ok = false;
    mfxVideoParam in = make_encode_param(test, low_power);
    mfxVideoParam par = in;

    mfxStatus status = MFXVideoENCODE_Query(session, &in, &par);
    if (status < MFX_ERR_NONE) {
        return "Query " + status_string(status);
    }
    std::string text = "Query " + status_string(status);

    status = MFXVideoENCODE_Init(session, &par);
    text += ", Init " + status_string(status);
    if (status < MFX_ERR_NONE) {
        return text;
    }

    mfxVideoParam actual{};
    MFXVideoENCODE_GetVideoParam(session, &actual);
    const size_t multiplier = actual.mfx.BRCParamMultiplier != 0 ? actual.mfx.BRCParamMultiplier : 1;
    std::vector<mfxU8> buffer(std::max<size_t>(actual.mfx.BufferSizeInKB * multiplier * 1000, 4u << 20));
    mfxBitstream bitstream{};
    bitstream.Data = buffer.data();
    bitstream.MaxLength = static_cast<mfxU32>(buffer.size());

    mfxSyncPoint sync = nullptr;
    int frames_fed = 0;
    for (; frames_fed < 8 && sync == nullptr;) {
        mfxFrameSurface1 *surface = nullptr;
        status = MFXMemory_GetSurfaceForEncode(session, &surface);
        if (status < MFX_ERR_NONE || surface == nullptr) {
            text += ", GetSurfaceForEncode " + status_string(status);
            break;
        }
        status = MFXVideoENCODE_EncodeFrameAsync(session, nullptr, surface, &bitstream, &sync);
        surface->FrameInterface->Release(surface);
        ++frames_fed;
        if (status == MFX_WRN_DEVICE_BUSY) {
            Sleep(1);
            continue;
        }
        if (status < MFX_ERR_NONE && status != MFX_ERR_MORE_DATA) {
            text += ", EncodeFrameAsync " + status_string(status);
            break;
        }
    }

    if (sync != nullptr) {
        status = MFXVideoCORE_SyncOperation(session, sync, 5000);
        if (status == MFX_ERR_NONE && bitstream.DataLength > 0) {
            ok = true;
            char line[128];
            std::snprintf(line, sizeof(line), ", encoded 1 frame after %d input (%u bytes), LowPower=%s", frames_fed,
                          bitstream.DataLength, actual.mfx.LowPower == MFX_CODINGOPTION_ON ? "on" : "off");
            text += line;
        } else {
            text += ", SyncOperation " + status_string(status);
        }
    } else if (status >= MFX_ERR_NONE || status == MFX_ERR_MORE_DATA) {
        text += ", no output after " + std::to_string(frames_fed) + " frames";
    }

    MFXVideoENCODE_Close(session);
    return text;
}

void probe_vpl_encode(mfxLoader loader, mfxU32 impl_index)
{
    std::printf("    encode test (%ux%u, CBR 10 Mbps, no B-frames, AsyncDepth=1, system-memory input):\n", kTestWidth,
                kTestHeight);
    for (const EncodeCase &test : kEncodeCases) {
        std::string result;
        bool ok = false;
        const mfxU16 low_power_modes[] = {MFX_CODINGOPTION_ON, MFX_CODINGOPTION_OFF};
        for (const mfxU16 low_power : low_power_modes) {
            mfxSession session = nullptr;
            const mfxStatus status = MFXCreateSession(loader, impl_index, &session);
            if (status != MFX_ERR_NONE) {
                result = "MFXCreateSession " + status_string(status);
                break;
            }
            result = try_encode_vpl(session, test, low_power, ok);
            MFXClose(session);
            if (ok) {
                break;
            }
            result += low_power == MFX_CODINGOPTION_ON ? "  [LowPower=on]" : "  [LowPower=off]";
        }
        std::printf("      %-18s %s  %s\n", test.name, ok ? "YES" : "no ", result.c_str());
    }
}

void probe_vpl()
{
    std::printf("\n== Intel VPL ==\n");

    mfxLoader loader = MFXLoad();
    if (loader == nullptr) {
        std::printf("MFXLoad failed\n");
        return;
    }

    mfxConfig config = MFXCreateConfig(loader);
    mfxVariant value{};
    value.Version.Version = MFX_VARIANT_VERSION;
    value.Type = MFX_VARIANT_TYPE_U32;
    value.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
    MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8 *>("mfxImplDescription.Impl"), value);

    mfxU32 index = 0;
    for (;; ++index) {
        mfxHDL handle = nullptr;
        if (MFXEnumImplementations(loader, index, MFX_IMPLCAPS_IMPLDESCSTRUCTURE, &handle) != MFX_ERR_NONE) {
            break;
        }
        const auto *desc = static_cast<const mfxImplDescription *>(handle);

        std::printf("\nimplementation %u: %s\n", index, desc->ImplName);
        std::printf("    api=%u.%u accel=%s vendor=0x%04x device_id=%s adapter_type=%u\n", desc->ApiVersion.Major,
                    desc->ApiVersion.Minor, accel_name(desc->AccelerationMode), desc->VendorID, desc->Dev.DeviceID,
                    desc->Dev.MediaAdapterType);

        mfxHDL path = nullptr;
        if (MFXEnumImplementations(loader, index, MFX_IMPLCAPS_IMPLPATH, &path) == MFX_ERR_NONE) {
            std::printf("    runtime: %s\n", static_cast<const char *>(path));
            MFXDispReleaseImplDescription(loader, path);
        }

        std::printf("    encoders claimed (%u):\n", desc->Enc.NumCodecs);
        for (mfxU16 i = 0; i < desc->Enc.NumCodecs; ++i) {
            print_codec_summary(desc->Enc.Codecs[i]);
        }
        std::printf("    decoders claimed (%u):\n", desc->Dec.NumCodecs);
        for (mfxU16 i = 0; i < desc->Dec.NumCodecs; ++i) {
            print_codec_summary(desc->Dec.Codecs[i]);
        }

        MFXDispReleaseImplDescription(loader, handle);
        probe_vpl_encode(loader, index);
    }

    if (index == 0) {
        std::printf("no hardware implementation found\n");
    }
    MFXUnload(loader);
}

// ---------------------------------------------------------------- NVIDIA NVENC & NVDEC

const char *nvenc_status_name(NVENCSTATUS st)
{
    switch (st) {
    case NV_ENC_SUCCESS:
        return "SUCCESS";
    case NV_ENC_ERR_NO_ENCODE_DEVICE:
        return "NO_ENCODE_DEVICE";
    case NV_ENC_ERR_UNSUPPORTED_DEVICE:
        return "UNSUPPORTED_DEVICE";
    case NV_ENC_ERR_INVALID_ENCODERDEVICE:
        return "INVALID_ENCODERDEVICE";
    case NV_ENC_ERR_INVALID_DEVICE:
        return "INVALID_DEVICE";
    case NV_ENC_ERR_DEVICE_NOT_EXIST:
        return "DEVICE_NOT_EXIST";
    case NV_ENC_ERR_INVALID_PTR:
        return "INVALID_PTR";
    case NV_ENC_ERR_INVALID_PARAM:
        return "INVALID_PARAM";
    case NV_ENC_ERR_INVALID_CALL:
        return "INVALID_CALL";
    case NV_ENC_ERR_OUT_OF_MEMORY:
        return "OUT_OF_MEMORY";
    case NV_ENC_ERR_UNSUPPORTED_PARAM:
        return "UNSUPPORTED_PARAM";
    case NV_ENC_ERR_INVALID_VERSION:
        return "INVALID_VERSION";
    case NV_ENC_ERR_RESOURCE_REGISTER_FAILED:
        return "RESOURCE_REGISTER_FAILED";
    default:
        return "ERR";
    }
}

const char *nvenc_fmt_name(NV_ENC_BUFFER_FORMAT fmt)
{
    switch (fmt) {
    case NV_ENC_BUFFER_FORMAT_NV12:
        return "NV12";
    case NV_ENC_BUFFER_FORMAT_YV12:
        return "YV12";
    case NV_ENC_BUFFER_FORMAT_IYUV:
        return "IYUV";
    case NV_ENC_BUFFER_FORMAT_YUV444:
        return "YUV444P";
    case NV_ENC_BUFFER_FORMAT_YUV420_10BIT:
        return "P010";
    case NV_ENC_BUFFER_FORMAT_YUV444_10BIT:
        return "YUV444_10";
    case NV_ENC_BUFFER_FORMAT_ARGB:
        return "ARGB(BGRA)";
    case NV_ENC_BUFFER_FORMAT_ARGB10:
        return "ARGB10";
    case NV_ENC_BUFFER_FORMAT_AYUV:
        return "AYUV";
    case NV_ENC_BUFFER_FORMAT_ABGR:
        return "ABGR(RGBA)";
    case NV_ENC_BUFFER_FORMAT_ABGR10:
        return "ABGR10";
    default:
        return "other";
    }
}

int query_nvenc_cap(const NV_ENCODE_API_FUNCTION_LIST &fn, void *enc, const GUID &codec_guid, NV_ENC_CAPS cap)
{
    NV_ENC_CAPS_PARAM param{};
    param.version = NV_ENC_CAPS_PARAM_VER;
    param.capsToQuery = cap;
    int val = -1;
    if (fn.nvEncGetEncodeCaps(enc, codec_guid, &param, &val) != NV_ENC_SUCCESS) {
        return -1;
    }
    return val;
}

struct NvencTestCase {
    const char *label;
    GUID codec_guid;
    GUID profile_guid;
    DXGI_FORMAT dxgi_format;
    NV_ENC_BUFFER_FORMAT nv_format;
    uint32_t chroma_idc; // 1 = 4:2:0, 3 = 4:4:4
};

void try_nvenc_d3d11_encode(const NV_ENCODE_API_FUNCTION_LIST &fn, ID3D11Device *device, const NvencTestCase &tc)
{
    void *enc = nullptr;
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open_params{};
    open_params.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open_params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open_params.device = device;
    open_params.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS st = fn.nvEncOpenEncodeSessionEx(&open_params, &enc);
    if (st != NV_ENC_SUCCESS || enc == nullptr) {
        std::printf("      %-30s no   OpenEncodeSessionEx %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        return;
    }

    NV_ENC_PRESET_CONFIG preset_cfg{};
    preset_cfg.version = NV_ENC_PRESET_CONFIG_VER;
    preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;
    st = fn.nvEncGetEncodePresetConfigEx(enc, tc.codec_guid, NV_ENC_PRESET_P4_GUID,
                                         NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset_cfg);
    if (st != NV_ENC_SUCCESS) {
        std::printf("      %-30s no   GetEncodePresetConfigEx %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    NV_ENC_CONFIG cfg = preset_cfg.presetCfg;
    cfg.profileGUID = tc.profile_guid;
    cfg.gopLength = NVENC_INFINITE_GOPLENGTH;
    cfg.frameIntervalP = 1;
    cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    cfg.rcParams.averageBitRate = 20'000'000;
    cfg.rcParams.maxBitRate = 20'000'000;
    cfg.rcParams.zeroReorderDelay = 1;
    cfg.rcParams.enableLookahead = 0;

    if (IsEqualGUID(tc.codec_guid, NV_ENC_CODEC_H264_GUID)) {
        cfg.encodeCodecConfig.h264Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        cfg.encodeCodecConfig.h264Config.repeatSPSPPS = 1;
        cfg.encodeCodecConfig.h264Config.chromaFormatIDC = tc.chroma_idc;
        cfg.encodeCodecConfig.h264Config.maxNumRefFrames = 12;
        cfg.encodeCodecConfig.h264Config.numRefL0 = NV_ENC_NUM_REF_FRAMES_1;
    } else if (IsEqualGUID(tc.codec_guid, NV_ENC_CODEC_HEVC_GUID)) {
        cfg.encodeCodecConfig.hevcConfig.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        cfg.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
        cfg.encodeCodecConfig.hevcConfig.chromaFormatIDC = tc.chroma_idc;
        cfg.encodeCodecConfig.hevcConfig.maxNumRefFramesInDPB = 12;
        cfg.encodeCodecConfig.hevcConfig.numRefL0 = NV_ENC_NUM_REF_FRAMES_1;
        cfg.encodeCodecConfig.hevcConfig.inputBitDepth = NV_ENC_BIT_DEPTH_8;
        cfg.encodeCodecConfig.hevcConfig.outputBitDepth = NV_ENC_BIT_DEPTH_8;
    } else if (IsEqualGUID(tc.codec_guid, NV_ENC_CODEC_AV1_GUID)) {
        cfg.encodeCodecConfig.av1Config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        cfg.encodeCodecConfig.av1Config.repeatSeqHdr = 1;
        cfg.encodeCodecConfig.av1Config.chromaFormatIDC = tc.chroma_idc;
        cfg.encodeCodecConfig.av1Config.maxNumRefFramesInDPB = 8;
        cfg.encodeCodecConfig.av1Config.numFwdRefs = NV_ENC_NUM_REF_FRAMES_1;
        cfg.encodeCodecConfig.av1Config.inputBitDepth = NV_ENC_BIT_DEPTH_8;
        cfg.encodeCodecConfig.av1Config.outputBitDepth = NV_ENC_BIT_DEPTH_8;
    }

    NV_ENC_INITIALIZE_PARAMS init{};
    init.version = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeGUID = tc.codec_guid;
    init.presetGUID = NV_ENC_PRESET_P4_GUID;
    init.encodeWidth = kTestWidth;
    init.encodeHeight = kTestHeight;
    init.darWidth = kTestWidth;
    init.darHeight = kTestHeight;
    init.frameRateNum = 60;
    init.frameRateDen = 1;
    init.enableEncodeAsync = 0;
    init.enablePTD = 1;
    init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    init.encodeConfig = &cfg;

    st = fn.nvEncInitializeEncoder(enc, &init);
    if (st != NV_ENC_SUCCESS) {
        std::printf("      %-30s no   InitializeEncoder %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    D3D11_TEXTURE2D_DESC tdesc{};
    tdesc.Width = kTestWidth;
    tdesc.Height = kTestHeight;
    tdesc.MipLevels = 1;
    tdesc.ArraySize = 1;
    tdesc.Format = tc.dxgi_format;
    tdesc.SampleDesc.Count = 1;
    tdesc.Usage = D3D11_USAGE_DEFAULT;
    tdesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> tex;
    const HRESULT hr = device->CreateTexture2D(&tdesc, nullptr, &tex);
    if (FAILED(hr)) {
        std::printf("      %-30s no   CreateTexture2D(RENDER_TARGET) hr=0x%08lx\n", tc.label,
                    static_cast<unsigned long>(hr));
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    NV_ENC_REGISTER_RESOURCE reg{};
    reg.version = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
    reg.width = kTestWidth;
    reg.height = kTestHeight;
    reg.pitch = 0;
    reg.subResourceIndex = 0;
    reg.resourceToRegister = tex.Get();
    reg.bufferFormat = tc.nv_format;
    reg.bufferUsage = NV_ENC_INPUT_IMAGE;
    st = fn.nvEncRegisterResource(enc, &reg);
    if (st != NV_ENC_SUCCESS) {
        std::printf("      %-30s no   RegisterResource %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    NV_ENC_CREATE_BITSTREAM_BUFFER bs{};
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    st = fn.nvEncCreateBitstreamBuffer(enc, &bs);
    if (st != NV_ENC_SUCCESS) {
        std::printf("      %-30s no   CreateBitstreamBuffer %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        fn.nvEncUnregisterResource(enc, reg.registeredResource);
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    NV_ENC_MAP_INPUT_RESOURCE map{};
    map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = reg.registeredResource;
    st = fn.nvEncMapInputResource(enc, &map);
    if (st != NV_ENC_SUCCESS) {
        std::printf("      %-30s no   MapInputResource %s(%d)\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st));
        fn.nvEncDestroyBitstreamBuffer(enc, bs.bitstreamBuffer);
        fn.nvEncUnregisterResource(enc, reg.registeredResource);
        fn.nvEncDestroyEncoder(enc);
        return;
    }

    NV_ENC_PIC_PARAMS pic{};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = kTestWidth;
    pic.inputHeight = kTestHeight;
    pic.inputPitch = kTestWidth;
    pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    pic.frameIdx = 0;
    pic.inputTimeStamp = 100;
    pic.inputBuffer = map.mappedResource;
    pic.outputBitstream = bs.bitstreamBuffer;
    pic.bufferFmt = map.mappedBufferFmt;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    st = fn.nvEncEncodePicture(enc, &pic);

    uint32_t out_bytes = 0;
    if (st == NV_ENC_SUCCESS) {
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bs.bitstreamBuffer;
        if (fn.nvEncLockBitstream(enc, &lock) == NV_ENC_SUCCESS) {
            out_bytes = lock.bitstreamSizeInBytes;
            fn.nvEncUnlockBitstream(enc, bs.bitstreamBuffer);
        }
    }
    fn.nvEncUnmapInputResource(enc, map.mappedResource);
    fn.nvEncDestroyBitstreamBuffer(enc, bs.bitstreamBuffer);
    fn.nvEncUnregisterResource(enc, reg.registeredResource);
    fn.nvEncDestroyEncoder(enc);

    if (st == NV_ENC_SUCCESS && out_bytes > 0) {
        std::printf("      %-30s YES  encoded 1 D3D11 frame (%u bytes, zero-copy RENDER_TARGET)\n", tc.label,
                    out_bytes);
    } else {
        std::printf("      %-30s no   EncodePicture %s(%d), bytes=%u\n", tc.label, nvenc_status_name(st),
                    static_cast<int>(st), out_bytes);
    }
}

void probe_nvidia_nvdec(const AdapterEntry &entry)
{
    CudaFunctions *cu = nullptr;
    CuvidFunctions *cv = nullptr;
    if (cuda_load_functions(&cu, nullptr) != 0 || cu == nullptr) {
        std::printf("    NVDEC: nvcuda.dll not available\n");
        return;
    }
    if (cuvid_load_functions(&cv, nullptr) != 0 || cv == nullptr) {
        std::printf("    NVDEC: nvcuvid.dll not available\n");
        cuda_free_functions(&cu);
        return;
    }

    if (cu->cuInit(0) != CUDA_SUCCESS) {
        std::printf("    NVDEC: cuInit failed\n");
        cuvid_free_functions(&cv);
        cuda_free_functions(&cu);
        return;
    }

    int driver_ver = 0;
    cu->cuDriverGetVersion(&driver_ver);
    CUdevice cudev = 0;
    if (cu->cuD3D11GetDevice(&cudev, entry.adapter.Get()) != CUDA_SUCCESS) {
        std::printf("    NVDEC: cuD3D11GetDevice failed for this adapter\n");
        cuvid_free_functions(&cv);
        cuda_free_functions(&cu);
        return;
    }

    CUcontext cuctx = nullptr;
    if (cu->cuCtxCreate(&cuctx, 0, cudev) != CUDA_SUCCESS || cuctx == nullptr) {
        std::printf("    NVDEC: cuCtxCreate failed\n");
        cuvid_free_functions(&cv);
        cuda_free_functions(&cu);
        return;
    }

    std::printf("    NVDEC (CUDA driver %d.%d):\n", driver_ver / 1000, (driver_ver % 1000) / 10);
    struct DecCase {
        const char *name;
        cudaVideoCodec codec;
        cudaVideoChromaFormat chroma;
        unsigned int bit_depth_minus8;
    };
    const DecCase dec_cases[] = {
        {"H.264 4:2:0 8bit", cudaVideoCodec_H264, cudaVideoChromaFormat_420, 0},
        {"H.264 4:4:4 8bit", cudaVideoCodec_H264, cudaVideoChromaFormat_444, 0},
        {"HEVC  4:2:0 8bit", cudaVideoCodec_HEVC, cudaVideoChromaFormat_420, 0},
        {"HEVC  4:2:0 10bit", cudaVideoCodec_HEVC, cudaVideoChromaFormat_420, 2},
        {"HEVC  4:4:4 8bit", cudaVideoCodec_HEVC, cudaVideoChromaFormat_444, 0},
        {"HEVC  4:4:4 10bit", cudaVideoCodec_HEVC, cudaVideoChromaFormat_444, 2},
        {"AV1   4:2:0 8bit", cudaVideoCodec_AV1, cudaVideoChromaFormat_420, 0},
        {"AV1   4:4:4 8bit", cudaVideoCodec_AV1, cudaVideoChromaFormat_444, 0},
    };
    for (const DecCase &dc : dec_cases) {
        CUVIDDECODECAPS caps{};
        caps.eCodecType = dc.codec;
        caps.eChromaFormat = dc.chroma;
        caps.nBitDepthMinus8 = dc.bit_depth_minus8;
        const CUresult cr = cv->cuvidGetDecoderCaps(&caps);
        if (cr == CUDA_SUCCESS && caps.bIsSupported != 0) {
            std::printf("      %-20s YES  max=%ux%u engines=%u out_mask=0x%x\n", dc.name, caps.nMaxWidth,
                        caps.nMaxHeight, caps.nNumNVDECs, caps.nOutputFormatMask);
        } else {
            std::printf("      %-20s no\n", dc.name);
        }
    }

    // 验证 CUDA -> D3D11 Texture2DArray(R8_UNORM, ArraySize=3) 零 CPU 显存互操作能否注册与映射子切片。
    D3D11_TEXTURE2D_DESC tdesc{};
    tdesc.Width = kTestWidth;
    tdesc.Height = kTestHeight;
    tdesc.MipLevels = 1;
    tdesc.ArraySize = 3;
    tdesc.Format = DXGI_FORMAT_R8_UNORM;
    tdesc.SampleDesc.Count = 1;
    tdesc.Usage = D3D11_USAGE_DEFAULT;
    tdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex_yuv444;
    bool interop_ok = false;
    if (SUCCEEDED(entry.device->CreateTexture2D(&tdesc, nullptr, &tex_yuv444))) {
        CUgraphicsResource res = nullptr;
        if (cu->cuGraphicsD3D11RegisterResource(&res, tex_yuv444.Get(), CU_GRAPHICS_REGISTER_FLAGS_NONE)
            == CUDA_SUCCESS) {
            if (cu->cuGraphicsMapResources(1, &res, nullptr) == CUDA_SUCCESS) {
                CUarray arr0 = nullptr;
                CUarray arr1 = nullptr;
                CUarray arr2 = nullptr;
                interop_ok = (cu->cuGraphicsSubResourceGetMappedArray(&arr0, res, 0, 0) == CUDA_SUCCESS
                              && cu->cuGraphicsSubResourceGetMappedArray(&arr1, res, 1, 0) == CUDA_SUCCESS
                              && cu->cuGraphicsSubResourceGetMappedArray(&arr2, res, 2, 0) == CUDA_SUCCESS
                              && arr0 != nullptr && arr1 != nullptr && arr2 != nullptr);
                cu->cuGraphicsUnmapResources(1, &res, nullptr);
            }
            cu->cuGraphicsUnregisterResource(res);
        }
    }
    std::printf("      CUDA->D3D11 R8x3 Texture2DArray interop: %s\n", interop_ok ? "YES" : "no");

    cu->cuCtxDestroy(cuctx);
    cuvid_free_functions(&cv);
    cuda_free_functions(&cu);
}

void probe_nvidia(const std::vector<AdapterEntry> &adapters)
{
    std::printf("\n== NVIDIA NVENC / NVDEC ==\n");

    NvencFunctions *nvlib = nullptr;
    if (nvenc_load_functions(&nvlib, nullptr) != 0 || nvlib == nullptr) {
        std::printf("nvEncodeAPI64.dll not found\n");
        return;
    }

    uint32_t max_ver = 0;
    if (nvlib->NvEncodeAPIGetMaxSupportedVersion != nullptr
        && nvlib->NvEncodeAPIGetMaxSupportedVersion(&max_ver) == NV_ENC_SUCCESS) {
        std::printf("driver max NvEncodeAPI version: %u.%u (compiled header: %u.%u)\n", max_ver >> 4, max_ver & 0xf,
                    NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION);
    }

    NV_ENCODE_API_FUNCTION_LIST fn{};
    fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    NVENCSTATUS st = nvlib->NvEncodeAPICreateInstance(&fn);
    if (st != NV_ENC_SUCCESS) {
        std::printf("NvEncodeAPICreateInstance failed: %s(%d)\n", nvenc_status_name(st), static_cast<int>(st));
        nvenc_free_functions(&nvlib);
        return;
    }

    size_t nvidia_count = 0;
    for (const AdapterEntry &entry : adapters) {
        if (entry.desc.VendorId != 0x10de) {
            continue;
        }
        ++nvidia_count;
        std::printf("\nadapter %u: %s (luid=%08lx:%08lx)\n", entry.index, narrow(entry.desc.Description).c_str(),
                    static_cast<unsigned long>(entry.desc.AdapterLuid.HighPart),
                    static_cast<unsigned long>(entry.desc.AdapterLuid.LowPart));

        void *enc = nullptr;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open_params{};
        open_params.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open_params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        open_params.device = entry.device.Get();
        open_params.apiVersion = NVENCAPI_VERSION;
        st = fn.nvEncOpenEncodeSessionEx(&open_params, &enc);
        if (st != NV_ENC_SUCCESS || enc == nullptr) {
            std::printf("    NvEncOpenEncodeSessionEx failed: %s(%d)\n", nvenc_status_name(st), static_cast<int>(st));
            continue;
        }

        uint32_t guid_count = 0;
        fn.nvEncGetEncodeGUIDCount(enc, &guid_count);
        std::vector<GUID> guids(guid_count);
        if (guid_count > 0) {
            fn.nvEncGetEncodeGUIDs(enc, guids.data(), guid_count, &guid_count);
        }

        struct CodecItem {
            const char *name;
            GUID guid;
        };
        const CodecItem codecs[] = {
            {"H.264", NV_ENC_CODEC_H264_GUID},
            {"HEVC", NV_ENC_CODEC_HEVC_GUID},
            {"AV1", NV_ENC_CODEC_AV1_GUID},
        };

        std::printf("    NVENC capabilities:\n");
        for (const CodecItem &c : codecs) {
            const bool supported = std::find(guids.begin(), guids.end(), c.guid) != guids.end();
            if (!supported) {
                std::printf("      %-5s NOT SUPPORTED\n", c.name);
                continue;
            }
            const int max_w = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_WIDTH_MAX);
            const int max_h = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_HEIGHT_MAX);
            const int yuv444 = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_SUPPORT_YUV444_ENCODE);
            const int bit10 = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_SUPPORT_10BIT_ENCODE);
            const int rfi = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_SUPPORT_REF_PIC_INVALIDATION);
            const int max_ltr = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_NUM_MAX_LTR_FRAMES);
            const int multi_ref = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_SUPPORT_MULTIPLE_REF_FRAMES);
            const int intra_ref = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_SUPPORT_INTRA_REFRESH);
            const int engines = query_nvenc_cap(fn, enc, c.guid, NV_ENC_CAPS_NUM_ENCODER_ENGINES);

            uint32_t fmt_count = 0;
            fn.nvEncGetInputFormatCount(enc, c.guid, &fmt_count);
            std::vector<NV_ENC_BUFFER_FORMAT> fmts(fmt_count);
            if (fmt_count > 0) {
                fn.nvEncGetInputFormats(enc, c.guid, fmts.data(), fmt_count, &fmt_count);
            }
            std::string fmt_str;
            for (uint32_t i = 0; i < fmt_count; ++i) {
                fmt_str += std::string(" ") + nvenc_fmt_name(fmts[i]);
            }

            std::printf("      %-5s YES  max=%dx%d 444=%d 10bit=%d RFI=%d max_ltr=%d multi_ref=%d intra_refresh=%d "
                        "engines=%d inputs=[%s ]\n",
                        c.name, max_w, max_h, yuv444, bit10, rfi, max_ltr, multi_ref, intra_ref, engines,
                        fmt_str.c_str());
        }

        fn.nvEncDestroyEncoder(enc);

        std::printf("    NVENC D3D11 zero-copy encode test (%ux%u, P4 + ULTRA_LOW_LATENCY, VBR 20 Mbps):\n",
                    kTestWidth, kTestHeight);
        const NvencTestCase tests[] = {
            {"H.264 4:2:0 (NV12 D3D11)", NV_ENC_CODEC_H264_GUID, NV_ENC_H264_PROFILE_HIGH_GUID, DXGI_FORMAT_NV12,
             NV_ENC_BUFFER_FORMAT_NV12, 1},
            {"H.264 4:4:4 (BGRA D3D11)", NV_ENC_CODEC_H264_GUID, NV_ENC_H264_PROFILE_HIGH_444_GUID,
             DXGI_FORMAT_B8G8R8A8_UNORM, NV_ENC_BUFFER_FORMAT_ARGB, 3},
            {"H.264 4:4:4 (AYUV D3D11)", NV_ENC_CODEC_H264_GUID, NV_ENC_H264_PROFILE_HIGH_444_GUID, DXGI_FORMAT_AYUV,
             NV_ENC_BUFFER_FORMAT_AYUV, 3},
            {"HEVC  4:2:0 (NV12 D3D11)", NV_ENC_CODEC_HEVC_GUID, NV_ENC_HEVC_PROFILE_MAIN_GUID, DXGI_FORMAT_NV12,
             NV_ENC_BUFFER_FORMAT_NV12, 1},
            {"HEVC  4:4:4 (BGRA D3D11)", NV_ENC_CODEC_HEVC_GUID, NV_ENC_HEVC_PROFILE_FREXT_GUID,
             DXGI_FORMAT_B8G8R8A8_UNORM, NV_ENC_BUFFER_FORMAT_ARGB, 3},
            {"HEVC  4:4:4 (AYUV D3D11)", NV_ENC_CODEC_HEVC_GUID, NV_ENC_HEVC_PROFILE_FREXT_GUID, DXGI_FORMAT_AYUV,
             NV_ENC_BUFFER_FORMAT_AYUV, 3},
            {"AV1   4:2:0 (NV12 D3D11)", NV_ENC_CODEC_AV1_GUID, NV_ENC_AV1_PROFILE_MAIN_GUID, DXGI_FORMAT_NV12,
             NV_ENC_BUFFER_FORMAT_NV12, 1},
        };
        for (const NvencTestCase &tc : tests) {
            try_nvenc_d3d11_encode(fn, entry.device.Get(), tc);
        }

        probe_nvidia_nvdec(entry);
    }

    if (nvidia_count == 0) {
        std::printf("no NVIDIA display adapter found\n");
    }
    nvenc_free_functions(&nvlib);
}

// ---------------------------------------------------------------- AMD AMF

const char *amf_accel_name(amf::AMF_ACCELERATION_TYPE t)
{
    switch (t) {
    case amf::AMF_ACCEL_HARDWARE:
        return "HARDWARE";
    case amf::AMF_ACCEL_GPU:
        return "GPU";
    case amf::AMF_ACCEL_SOFTWARE:
        return "SOFTWARE";
    case amf::AMF_ACCEL_NOT_SUPPORTED:
    default:
        return "NOT_SUPPORTED";
    }
}

const char *amf_surface_fmt_name(amf::AMF_SURFACE_FORMAT fmt)
{
    switch (fmt) {
    case amf::AMF_SURFACE_NV12:
        return "NV12";
    case amf::AMF_SURFACE_P010:
        return "P010";
    case amf::AMF_SURFACE_P012:
        return "P012";
    case amf::AMF_SURFACE_P016:
        return "P016";
    case amf::AMF_SURFACE_BGRA:
        return "BGRA";
    case amf::AMF_SURFACE_RGBA:
        return "RGBA";
    case amf::AMF_SURFACE_ARGB:
        return "ARGB";
    case amf::AMF_SURFACE_RGBA_F16:
        return "RGBA_F16";
    case amf::AMF_SURFACE_R10G10B10A2:
        return "R10G10B10A2";
    case amf::AMF_SURFACE_YUV420P:
        return "YUV420P";
    case amf::AMF_SURFACE_YV12:
        return "YV12";
    case amf::AMF_SURFACE_AYUV:
        return "AYUV";
    case amf::AMF_SURFACE_Y410:
        return "Y410";
    case amf::AMF_SURFACE_Y416:
        return "Y416";
    default:
        return "other";
    }
}

amf_int64 query_amf_prop_max(amf::AMFComponent *comp, const wchar_t *prop_name)
{
    const amf::AMFPropertyInfo *info = nullptr;
    if (comp != nullptr && comp->GetPropertyInfo(prop_name, &info) == AMF_OK && info != nullptr
        && info->maxValue.type == amf::AMF_VARIANT_INT64) {
        return info->maxValue.int64Value;
    }
    return -1;
}

void try_amf_d3d11_encode_and_decode(amf::AMFFactory *factory, amf::AMFContext *ctx, ID3D11Device *device,
                                     const char *label, const wchar_t *enc_id, const wchar_t *dec_id, int kind)
{
    amf::AMFComponentPtr enc;
    AMF_RESULT res = factory->CreateComponent(ctx, enc_id, &enc);
    if (res != AMF_OK || enc == nullptr) {
        std::printf("      %-30s no   CreateComponent(%d)\n", label, static_cast<int>(res));
        return;
    }

    amf::AMFCapsPtr caps;
    if (enc->GetCaps(&caps) != AMF_OK || caps == nullptr || caps->GetAccelerationType() != amf::AMF_ACCEL_HARDWARE) {
        std::printf("      %-30s no   not hardware-accelerated\n", label);
        enc->Terminate();
        return;
    }

    const AMFSize fsize = AMFConstructSize(kTestWidth, kTestHeight);
    const AMFRate frate = AMFConstructRate(60, 1);
    const amf_int64 bps = 20'000'000;
    if (kind == 0) {
        enc->SetProperty(AMF_VIDEO_ENCODER_USAGE, static_cast<amf_int64>(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
        enc->SetProperty(AMF_VIDEO_ENCODER_PROFILE, static_cast<amf_int64>(AMF_VIDEO_ENCODER_PROFILE_HIGH));
        enc->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, fsize);
        enc->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, frate);
        enc->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED));
        enc->SetProperty(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true);
        enc->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, static_cast<amf_int64>(50));
    } else if (kind == 1) {
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY));
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, fsize);
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, frate);
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED));
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true);
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, static_cast<amf_int64>(50));
    } else {
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_USAGE,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY));
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMESIZE, fsize);
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, frate);
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED));
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE_LOWEST_LATENCY));
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_PEAK_BITRATE, bps);
        enc->SetProperty(AMF_VIDEO_ENCODER_AV1_QUERY_TIMEOUT, static_cast<amf_int64>(50));
    }

    res = enc->Init(amf::AMF_SURFACE_NV12, kTestWidth, kTestHeight);
    if (res != AMF_OK) {
        std::printf("      %-30s no   Init(%d)\n", label, static_cast<int>(res));
        enc->Terminate();
        return;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kTestWidth;
    td.Height = kTestHeight;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    const HRESULT hr = device->CreateTexture2D(&td, nullptr, &tex);
    if (FAILED(hr)) {
        std::printf("      %-30s no   CreateTexture2D(NV12 RENDER_TARGET) hr=0x%08lx\n", label,
                    static_cast<unsigned long>(hr));
        enc->Terminate();
        return;
    }

    amf::AMFSurfacePtr in_surf;
    res = ctx->CreateSurfaceFromDX11Native(tex.Get(), &in_surf, nullptr);
    if (res != AMF_OK || in_surf == nullptr) {
        std::printf("      %-30s no   CreateSurfaceFromDX11Native(%d)\n", label, static_cast<int>(res));
        enc->Terminate();
        return;
    }
    if (kind == 0) {
        in_surf->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                             static_cast<amf_int64>(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR));
        in_surf->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
        in_surf->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
    } else if (kind == 1) {
        in_surf->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                             static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR));
        in_surf->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
    } else {
        in_surf->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE,
                             static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE_KEY));
        in_surf->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_INSERT_SEQUENCE_HEADER, true);
    }

    res = enc->SubmitInput(in_surf);
    in_surf = nullptr;
    amf::AMFDataPtr out_data;
    if (res == AMF_OK) {
        for (int attempt = 0; attempt < 200; ++attempt) {
            res = enc->QueryOutput(&out_data);
            if (res == AMF_OK && out_data != nullptr) {
                break;
            }
            if (res != AMF_REPEAT) {
                break;
            }
            Sleep(1);
        }
    }
    amf::AMFBufferPtr ebuf(out_data);
    const size_t out_bytes = (ebuf != nullptr) ? ebuf->GetSize() : 0;

    bool dec_zero_copy = false;
    if (out_bytes > 0 && dec_id != nullptr) {
        amf::AMFComponentPtr dec;
        if (factory->CreateComponent(ctx, dec_id, &dec) == AMF_OK && dec != nullptr) {
            amf::AMFCapsPtr dcaps;
            if (dec->GetCaps(&dcaps) == AMF_OK && dcaps != nullptr
                && dcaps->GetAccelerationType() == amf::AMF_ACCEL_HARDWARE) {
                dec->SetProperty(AMF_VIDEO_DECODER_REORDER_MODE,
                                 static_cast<amf_int64>(AMF_VIDEO_DECODER_MODE_LOW_LATENCY));
                dec->SetProperty(AMF_VIDEO_DECODER_LOW_LATENCY, true);
                if (dec->Init(amf::AMF_SURFACE_NV12, kTestWidth, kTestHeight) == AMF_OK) {
                    amf::AMFBufferPtr dbuf;
                    if (ctx->AllocBuffer(amf::AMF_MEMORY_HOST, out_bytes, &dbuf) == AMF_OK && dbuf != nullptr) {
                        std::memcpy(dbuf->GetNative(), ebuf->GetNative(), out_bytes);
                        if (dec->SubmitInput(dbuf) == AMF_OK) {
                            amf::AMFDataPtr ddata;
                            for (int attempt = 0; attempt < 100; ++attempt) {
                                const AMF_RESULT dr = dec->QueryOutput(&ddata);
                                if (dr == AMF_OK && ddata != nullptr) {
                                    break;
                                }
                                if (dr != AMF_REPEAT) {
                                    break;
                                }
                                Sleep(1);
                            }
                            amf::AMFSurfacePtr dsurf(ddata);
                            amf::AMFPlane *p0 = (dsurf != nullptr) ? dsurf->GetPlaneAt(0) : nullptr;
                            auto *dtex = p0 != nullptr ? static_cast<ID3D11Texture2D *>(p0->GetNative()) : nullptr;
                            if (dtex != nullptr) {
                                D3D11_TEXTURE2D_DESC dtd{};
                                dtex->GetDesc(&dtd);
                                dec_zero_copy = (dtd.Format == DXGI_FORMAT_NV12
                                                 && (dtd.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0);
                            }
                        }
                    }
                }
            }
            dec->Terminate();
        }
    }

    ebuf = nullptr;
    out_data = nullptr;
    enc->Terminate();

    if (out_bytes > 0) {
        std::printf("      %-30s YES  encoded 1 D3D11 frame (%zu bytes, zero-copy RENDER_TARGET, AMF_dec_SRV=%s)\n",
                    label, out_bytes, dec_zero_copy ? "yes" : "no");
    } else {
        std::printf("      %-30s no   encode produced 0 bytes (res=%d)\n", label, static_cast<int>(res));
    }
}

void probe_amf(const std::vector<AdapterEntry> &adapters)
{
    std::printf("\n== AMD AMF (Encoder + UVD/VCN Hardware Decoder) ==\n");

    HMODULE dll = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dll == nullptr) {
        std::printf("amfrt64.dll not found (no AMD GPU driver installed)\n");
        return;
    }

    auto query_ver = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(dll, AMF_QUERY_VERSION_FUNCTION_NAME));
    auto amf_init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll, AMF_INIT_FUNCTION_NAME));
    if (amf_init == nullptr) {
        std::printf("amfrt64.dll missing AMFInit\n");
        FreeLibrary(dll);
        return;
    }

    amf_uint64 runtime_ver = AMF_FULL_VERSION;
    if (query_ver != nullptr) {
        query_ver(&runtime_ver);
    }
    std::printf("AMF runtime version: %u.%u.%u.%u (compiled header: %u.%u.%u.%u)\n",
                static_cast<unsigned>((runtime_ver >> 48) & 0xffff),
                static_cast<unsigned>((runtime_ver >> 32) & 0xffff),
                static_cast<unsigned>((runtime_ver >> 16) & 0xffff), static_cast<unsigned>(runtime_ver & 0xffff),
                AMF_VERSION_MAJOR, AMF_VERSION_MINOR, AMF_VERSION_RELEASE, AMF_VERSION_BUILD_NUM);

    amf::AMFFactory *factory = nullptr;
    AMF_RESULT init_res = amf_init(AMF_FULL_VERSION, &factory);
    if (init_res != AMF_OK && runtime_ver != 0 && runtime_ver != AMF_FULL_VERSION) {
        init_res = amf_init(runtime_ver, &factory);
    }
    if (init_res != AMF_OK || factory == nullptr) {
        std::printf("AMFInit failed (%d)\n", static_cast<int>(init_res));
        FreeLibrary(dll);
        return;
    }

    size_t amd_count = 0;
    {
        for (const AdapterEntry &entry : adapters) {
            if (entry.desc.VendorId != 0x1002) {
                continue;
            }
            ++amd_count;
            std::printf("\nadapter %u: %s (luid=%08lx:%08lx)\n", entry.index, narrow(entry.desc.Description).c_str(),
                        static_cast<unsigned long>(entry.desc.AdapterLuid.HighPart),
                        static_cast<unsigned long>(entry.desc.AdapterLuid.LowPart));

            amf::AMFContextPtr ctx;
            if (factory->CreateContext(&ctx) != AMF_OK || ctx == nullptr) {
                std::printf("    CreateContext failed\n");
                continue;
            }
            const AMF_RESULT dx_res = ctx->InitDX11(entry.device.Get());
            if (dx_res != AMF_OK) {
                std::printf("    InitDX11 failed (%d)\n", static_cast<int>(dx_res));
                ctx->Terminate();
                continue;
            }

            struct AmfEncItem {
                const char *name;
                const wchar_t *id;
                const wchar_t *dec_id;
                const wchar_t *ltr_prop;
                const wchar_t *ref_prop;
                const wchar_t *inst_cap;
                const wchar_t *sav_cap;
                int kind;
            };
            const AmfEncItem enc_items[] = {
                {"H.264", AMFVideoEncoderVCE_AVC, AMFVideoDecoderUVD_H264_AVC, AMF_VIDEO_ENCODER_MAX_LTR_FRAMES,
                 AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, AMF_VIDEO_ENCODER_CAP_NUM_OF_HW_INSTANCES,
                 AMF_VIDEO_ENCODER_CAP_SUPPORT_SMART_ACCESS_VIDEO, 0},
                {"HEVC", AMFVideoEncoder_HEVC, AMFVideoDecoderHW_H265_HEVC, AMF_VIDEO_ENCODER_HEVC_MAX_LTR_FRAMES,
                 AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, AMF_VIDEO_ENCODER_HEVC_CAP_NUM_OF_HW_INSTANCES,
                 AMF_VIDEO_ENCODER_HEVC_CAP_SUPPORT_SMART_ACCESS_VIDEO, 1},
                {"AV1", AMFVideoEncoder_AV1, AMFVideoDecoderHW_AV1, AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES,
                 AMF_VIDEO_ENCODER_AV1_MAX_NUM_REFRAMES, AMF_VIDEO_ENCODER_AV1_CAP_NUM_OF_HW_INSTANCES,
                 AMF_VIDEO_ENCODER_AV1_CAP_SUPPORT_SMART_ACCESS_VIDEO, 2},
            };

            std::printf("    AMF encoder capabilities:\n");
            for (const AmfEncItem &c : enc_items) {
                amf::AMFComponentPtr comp;
                const AMF_RESULT cr = factory->CreateComponent(ctx, c.id, &comp);
                if (cr != AMF_OK || comp == nullptr) {
                    std::printf("      %-5s NOT SUPPORTED (CreateComponent=%d)\n", c.name, static_cast<int>(cr));
                    continue;
                }
                amf::AMFCapsPtr caps;
                if (comp->GetCaps(&caps) == AMF_OK && caps != nullptr) {
                    const auto accel = caps->GetAccelerationType();
                    amf_int32 min_w = 0, max_w = 0, min_h = 0, max_h = 0;
                    std::string fmt_list;
                    bool has_p010 = false;
                    bool has_444 = false;
                    amf::AMFIOCapsPtr in_caps;
                    if (caps->GetInputCaps(&in_caps) == AMF_OK && in_caps != nullptr) {
                        in_caps->GetWidthRange(&min_w, &max_w);
                        in_caps->GetHeightRange(&min_h, &max_h);
                        const amf_int32 nf = in_caps->GetNumOfFormats();
                        for (amf_int32 fi = 0; fi < nf; ++fi) {
                            amf::AMF_SURFACE_FORMAT sf = amf::AMF_SURFACE_UNKNOWN;
                            amf_bool native = false;
                            if (in_caps->GetFormatAt(fi, &sf, &native) == AMF_OK) {
                                fmt_list += std::string(" ") + amf_surface_fmt_name(sf) + (native ? "*" : "");
                                if (sf == amf::AMF_SURFACE_P010) {
                                    has_p010 = true;
                                }
                                if (sf == amf::AMF_SURFACE_AYUV || sf == amf::AMF_SURFACE_Y410
                                    || sf == amf::AMF_SURFACE_Y416) {
                                    has_444 = true;
                                }
                            }
                        }
                    }
                    amf_int64 max_ltr = query_amf_prop_max(comp, c.ltr_prop);
                    if (c.kind == 2 && max_ltr <= 0) {
                        caps->GetProperty(AMF_VIDEO_ENCODER_AV1_CAP_MAX_NUM_LTR_FRAMES, &max_ltr);
                    }
                    const amf_int64 max_ref = query_amf_prop_max(comp, c.ref_prop);
                    amf_int64 hw_inst = 1;
                    caps->GetProperty(c.inst_cap, &hw_inst);
                    amf_bool sav = false;
                    caps->GetProperty(c.sav_cap, &sav);

                    std::printf("      %-5s accel=%-13s max=%dx%d 444=%d 10bit=%d max_ltr=%lld max_ref=%lld "
                                "hw_instances=%lld SAV=%d inputs=[%s ]\n",
                                c.name, amf_accel_name(accel), max_w, max_h, has_444 ? 1 : 0, has_p010 ? 1 : 0,
                                static_cast<long long>(max_ltr), static_cast<long long>(max_ref),
                                static_cast<long long>(hw_inst), sav ? 1 : 0, fmt_list.c_str());
                } else {
                    std::printf("      %-5s GetCaps unavailable\n", c.name);
                }
                comp->Terminate();
            }

            std::printf("    AMF D3D11 zero-copy encode + decode test (%ux%u, SPEED + ULTRA_LOW_LATENCY, VBR 20 Mbps):\n",
                        kTestWidth, kTestHeight);
            try_amf_d3d11_encode_and_decode(factory, ctx, entry.device.Get(), "H.264 4:2:0 (NV12 D3D11)",
                                            AMFVideoEncoderVCE_AVC, AMFVideoDecoderUVD_H264_AVC, 0);
            try_amf_d3d11_encode_and_decode(factory, ctx, entry.device.Get(), "HEVC  4:2:0 (NV12 D3D11)",
                                            AMFVideoEncoder_HEVC, AMFVideoDecoderHW_H265_HEVC, 1);
            try_amf_d3d11_encode_and_decode(factory, ctx, entry.device.Get(), "AV1   4:2:0 (NV12 D3D11)",
                                            AMFVideoEncoder_AV1, AMFVideoDecoderHW_AV1, 2);

            std::printf("    AMF hardware decoder (UVD / VCN):\n");
            struct AmfDecItem {
                const char *name;
                const wchar_t *id;
                amf::AMF_SURFACE_FORMAT out_fmt;
            };
            const AmfDecItem dec_items[] = {
                {"H.264 4:2:0 8bit", AMFVideoDecoderUVD_H264_AVC, amf::AMF_SURFACE_NV12},
                {"HEVC  4:2:0 8bit", AMFVideoDecoderHW_H265_HEVC, amf::AMF_SURFACE_NV12},
                {"HEVC  4:2:0 10bit", AMFVideoDecoderHW_H265_MAIN10, amf::AMF_SURFACE_P010},
                {"VP9   4:2:0 8bit", AMFVideoDecoderHW_VP9, amf::AMF_SURFACE_NV12},
                {"AV1   4:2:0 8bit", AMFVideoDecoderHW_AV1, amf::AMF_SURFACE_NV12},
            };
            for (const AmfDecItem &d : dec_items) {
                amf::AMFComponentPtr dec;
                if (factory->CreateComponent(ctx, d.id, &dec) != AMF_OK || dec == nullptr) {
                    std::printf("      %-20s no\n", d.name);
                    continue;
                }
                amf::AMFCapsPtr dcaps;
                if (dec->GetCaps(&dcaps) == AMF_OK && dcaps != nullptr
                    && dcaps->GetAccelerationType() == amf::AMF_ACCEL_HARDWARE) {
                    amf_int32 min_w = 0, max_w = 0, min_h = 0, max_h = 0;
                    amf::AMFIOCapsPtr ic;
                    if (dcaps->GetInputCaps(&ic) == AMF_OK && ic != nullptr) {
                        ic->GetWidthRange(&min_w, &max_w);
                        ic->GetHeightRange(&min_h, &max_h);
                    }
                    amf_int64 streams = 0;
                    dcaps->GetProperty(AMF_VIDEO_DECODER_CAP_NUM_OF_STREAMS, &streams);
                    amf_bool sav = false;
                    dcaps->GetProperty(AMF_VIDEO_DECODER_CAP_SUPPORT_SMART_ACCESS_VIDEO, &sav);
                    const bool init_ok = (dec->Init(d.out_fmt, kTestWidth, kTestHeight) == AMF_OK);
                    std::printf("      %-20s %-4s max=%dx%d streams=%lld SAV=%d\n", d.name, init_ok ? "YES" : "no",
                                max_w, max_h, static_cast<long long>(streams), sav ? 1 : 0);
                } else {
                    std::printf("      %-20s no\n", d.name);
                }
                dec->Terminate();
            }

            ctx->Terminate();
        }
    }

    if (amd_count == 0) {
        std::printf("no AMD display adapter found\n");
    }
    factory = nullptr;
    FreeLibrary(dll);
}

} // namespace

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    const std::vector<AdapterEntry> adapters = probe_adapters();
    probe_vpl();
    probe_nvidia(adapters);
    probe_amf(adapters);
    return 0;
}
