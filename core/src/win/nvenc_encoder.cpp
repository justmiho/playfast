#include "nvenc_encoder.h"

#include "../log.h"
#include "../net/control_protocol.h"

#define FFNV_LOAD_FUNC(path) LoadLibraryExA((path), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
#define FFNV_SYM_FUNC(lib, sym) GetProcAddress((lib), (sym))
#define FFNV_FREE_FUNC(lib) FreeLibrary((lib))
#define FFNV_LOG_FUNC(logctx, msg, ...) ((void)(logctx))
#define FFNV_DEBUG_LOG_FUNC(logctx, msg, ...) ((void)(logctx))
#include <ffnvcodec/dynlink_loader.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pf::win {

namespace {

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
    case NV_ENC_ERR_INVALID_EVENT:
        return "INVALID_EVENT";
    case NV_ENC_ERR_INVALID_PARAM:
        return "INVALID_PARAM";
    case NV_ENC_ERR_INVALID_CALL:
        return "INVALID_CALL";
    case NV_ENC_ERR_OUT_OF_MEMORY:
        return "OUT_OF_MEMORY";
    case NV_ENC_ERR_ENCODER_NOT_INITIALIZED:
        return "ENCODER_NOT_INITIALIZED";
    case NV_ENC_ERR_UNSUPPORTED_PARAM:
        return "UNSUPPORTED_PARAM";
    case NV_ENC_ERR_LOCK_BUSY:
        return "LOCK_BUSY";
    case NV_ENC_ERR_NOT_ENOUGH_BUFFER:
        return "NOT_ENOUGH_BUFFER";
    case NV_ENC_ERR_INVALID_VERSION:
        return "INVALID_VERSION";
    case NV_ENC_ERR_MAP_FAILED:
        return "MAP_FAILED";
    case NV_ENC_ERR_NEED_MORE_INPUT:
        return "NEED_MORE_INPUT";
    case NV_ENC_ERR_ENCODER_BUSY:
        return "ENCODER_BUSY";
    case NV_ENC_ERR_RESOURCE_NOT_REGISTERED:
        return "RESOURCE_NOT_REGISTERED";
    case NV_ENC_ERR_RESOURCE_REGISTER_FAILED:
        return "RESOURCE_REGISTER_FAILED";
    case NV_ENC_ERR_RESOURCE_NOT_MAPPED:
        return "RESOURCE_NOT_MAPPED";
    case NV_ENC_ERR_UNIMPLEMENTED:
        return "UNIMPLEMENTED";
    default:
        return "ERR";
    }
}

std::string nvenc_error_string(const char *what, NVENCSTATUS st)
{
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s: NVENC %s (%d)", what, nvenc_status_name(st), static_cast<int>(st));
    return buf;
}

bool guid_in_list(const std::vector<GUID> &list, const GUID &target)
{
    for (const GUID &g : list) {
        if (IsEqualGUID(g, target)) {
            return true;
        }
    }
    return false;
}

int query_nvenc_cap(NV_ENCODE_API_FUNCTION_LIST &fn, void *enc, const GUID &codec_guid, NV_ENC_CAPS cap)
{
    NV_ENC_CAPS_PARAM param{};
    param.version = NV_ENC_CAPS_PARAM_VER;
    param.capsToQuery = cap;
    int val = 0;
    if (fn.nvEncGetEncodeCaps(enc, codec_guid, &param, &val) != NV_ENC_SUCCESS) {
        return 0;
    }
    return val;
}

bool open_nvenc_session(ID3D11Device *device, NvencFunctions *&out_nvlib, NV_ENCODE_API_FUNCTION_LIST &out_fn,
                        void *&out_enc, bool &unsupported, std::string &error)
{
    out_nvlib = nullptr;
    out_fn = {};
    out_enc = nullptr;

    if (nvenc_load_functions(&out_nvlib, nullptr) != 0 || out_nvlib == nullptr) {
        unsupported = true;
        error = "nvEncodeAPI64.dll not found in System32";
        return false;
    }

    if (out_nvlib->NvEncodeAPIGetMaxSupportedVersion != nullptr) {
        uint32_t max_ver = 0;
        if (out_nvlib->NvEncodeAPIGetMaxSupportedVersion(&max_ver) == NV_ENC_SUCCESS) {
            const uint32_t compiled_ver = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
            if (max_ver < compiled_ver) {
                char msg[128];
                std::snprintf(msg, sizeof(msg),
                              "NVIDIA driver NvEncodeAPI %u.%u is older than required %u.%u; please update GPU driver",
                              max_ver >> 4, max_ver & 0xfu, static_cast<unsigned>(NVENCAPI_MAJOR_VERSION),
                              static_cast<unsigned>(NVENCAPI_MINOR_VERSION));
                nvenc_free_functions(&out_nvlib);
                unsupported = true;
                error = msg;
                return false;
            }
        }
    }

    out_fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    NVENCSTATUS st = out_nvlib->NvEncodeAPICreateInstance(&out_fn);
    if (st != NV_ENC_SUCCESS) {
        nvenc_free_functions(&out_nvlib);
        unsupported = (st == NV_ENC_ERR_INVALID_VERSION || st == NV_ENC_ERR_NO_ENCODE_DEVICE);
        error = nvenc_error_string("NvEncodeAPICreateInstance", st);
        return false;
    }

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open_params{};
    open_params.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open_params.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open_params.device = device;
    open_params.apiVersion = NVENCAPI_VERSION;
    st = out_fn.nvEncOpenEncodeSessionEx(&open_params, &out_enc);
    if (st != NV_ENC_SUCCESS || out_enc == nullptr) {
        if (out_enc != nullptr && out_fn.nvEncDestroyEncoder != nullptr) {
            out_fn.nvEncDestroyEncoder(out_enc);
            out_enc = nullptr;
        }
        nvenc_free_functions(&out_nvlib);
        unsupported = (st == NV_ENC_ERR_NO_ENCODE_DEVICE || st == NV_ENC_ERR_UNSUPPORTED_DEVICE
                       || st == NV_ENC_ERR_DEVICE_NOT_EXIST || st == NV_ENC_ERR_INVALID_VERSION);
        error = nvenc_error_string("nvEncOpenEncodeSessionEx", st);
        return false;
    }
    return true;
}

bool query_supported_inputs(NV_ENCODE_API_FUNCTION_LIST &fn, void *enc, const GUID &codec_guid,
                            std::vector<NV_ENC_BUFFER_FORMAT> &formats)
{
    formats.clear();
    uint32_t count = 0;
    if (fn.nvEncGetInputFormatCount(enc, codec_guid, &count) != NV_ENC_SUCCESS || count == 0) {
        return false;
    }
    formats.resize(count);
    uint32_t got = 0;
    if (fn.nvEncGetInputFormats(enc, codec_guid, formats.data(), count, &got) != NV_ENC_SUCCESS) {
        formats.clear();
        return false;
    }
    formats.resize(got);
    return !formats.empty();
}

bool has_input_format(const std::vector<NV_ENC_BUFFER_FORMAT> &formats, NV_ENC_BUFFER_FORMAT fmt)
{
    return std::find(formats.begin(), formats.end(), fmt) != formats.end();
}

void fill_bt709_vui(NV_ENC_CONFIG_H264_VUI_PARAMETERS &vui, bool chroma_444)
{
    vui.videoSignalTypePresentFlag = 1;
    vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
    vui.videoFullRangeFlag = 0; // Studio range (16..235 / 16..240)
    vui.colourDescriptionPresentFlag = 1;
    vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    if (!chroma_444) {
        vui.chromaSampleLocationFlag = 1;
        vui.chromaSampleLocationTop = 0; // Left-aligned chroma
        vui.chromaSampleLocationBot = 0;
    } else {
        vui.chromaSampleLocationFlag = 0;
    }
}

constexpr size_t kInputSlotCount = 2;

void apply_nvenc_rc_bitrate(NV_ENC_RC_PARAMS &rc, uint32_t avg_bps)
{
    // 约 83 ms（5 帧）VBV 弹性窗 + 1.25x 峰值突发：消除连续滚屏密文字时 1 帧默认 VBV 顶爆 QP 导致的块状模糊，
    // 同时保持足够克制以兼顾公网中继限速与低延迟。
    const uint64_t peak_bps = std::min<uint64_t>(static_cast<uint64_t>(avg_bps) * 125ull / 100ull, 800'000'000ull);
    const uint64_t vbv_bits = std::clamp<uint64_t>(static_cast<uint64_t>(avg_bps) / 12ull, 250'000ull, 64'000'000ull);
    rc.averageBitRate = avg_bps;
    rc.maxBitRate = static_cast<uint32_t>(peak_bps);
    rc.vbvBufferSize = static_cast<uint32_t>(vbv_bits);
    rc.vbvInitialDelay = static_cast<uint32_t>(vbv_bits);
}

class NvencEncoder final : public VideoEncoder {
public:
    ~NvencEncoder() override { close(); }

    bool init(ComPtr<ID3D11Device> device, const EncoderConfig &config, bool &unsupported, std::string &error)
    {
        unsupported = false;
        if (device == nullptr || config.width == 0 || config.height == 0) {
            error = "invalid encoder dimensions or D3D11 device";
            return false;
        }

        device_ = std::move(device);
        ComPtr<ID3D11DeviceContext> ctx;
        device_->GetImmediateContext(&ctx);
        ComPtr<ID3D11Multithread> mt;
        if (ctx && SUCCEEDED(ctx.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        GUID codec_guid{};
        const char *codec_label = nullptr;
        switch (config.codec) {
        case PF_CODEC_H264:
            codec_guid = NV_ENC_CODEC_H264_GUID;
            codec_label = "H.264";
            break;
        case PF_CODEC_HEVC:
            codec_guid = NV_ENC_CODEC_HEVC_GUID;
            codec_label = "HEVC";
            break;
        case PF_CODEC_AV1:
            codec_guid = NV_ENC_CODEC_AV1_GUID;
            codec_label = "AV1";
            break;
        default:
            unsupported = true;
            error = "unknown video codec";
            return false;
        }

        if (config.chroma_444 && config.codec == PF_CODEC_AV1) {
            unsupported = true;
            error = "NVENC does not support AV1 4:4:4 hardware encoding";
            return false;
        }

        if (!open_nvenc_session(device_.Get(), nvlib_, fn_, enc_, unsupported, error)) {
            return false;
        }

        uint32_t guid_count = 0;
        if (fn_.nvEncGetEncodeGUIDCount(enc_, &guid_count) != NV_ENC_SUCCESS || guid_count == 0) {
            unsupported = true;
            error = "NVENC reported no supported encode GUIDs";
            close();
            return false;
        }
        std::vector<GUID> encode_guids(guid_count);
        uint32_t got_guids = 0;
        if (fn_.nvEncGetEncodeGUIDs(enc_, encode_guids.data(), guid_count, &got_guids) != NV_ENC_SUCCESS) {
            error = "nvEncGetEncodeGUIDs failed";
            close();
            return false;
        }
        encode_guids.resize(got_guids);
        if (!guid_in_list(encode_guids, codec_guid)) {
            unsupported = true;
            error = std::string("NVENC hardware on this GPU does not support ") + codec_label;
            close();
            return false;
        }

        const int max_w = query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_WIDTH_MAX);
        const int max_h = query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_HEIGHT_MAX);
        const int min_w = std::max(query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_WIDTH_MIN), 64);
        const int min_h = std::max(query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_HEIGHT_MIN), 64);
        if ((max_w > 0 && static_cast<int>(config.width) > max_w)
            || (max_h > 0 && static_cast<int>(config.height) > max_h)
            || static_cast<int>(config.width) < min_w || static_cast<int>(config.height) < min_h) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "resolution %ux%u outside NVENC %s hardware range (%dx%d..%dx%d)",
                          config.width, config.height, codec_label, min_w, min_h, max_w, max_h);
            unsupported = true;
            error = msg;
            close();
            return false;
        }

        std::vector<NV_ENC_BUFFER_FORMAT> input_fmts;
        if (!query_supported_inputs(fn_, enc_, codec_guid, input_fmts)) {
            unsupported = true;
            error = "NVENC reported no supported input formats";
            close();
            return false;
        }

        if (config.chroma_444) {
            if (query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_SUPPORT_YUV444_ENCODE) == 0
                || !has_input_format(input_fmts, NV_ENC_BUFFER_FORMAT_AYUV)) {
                unsupported = true;
                error = std::string("NVENC ") + codec_label + " 4:4:4 AYUV hardware encode is not supported";
                close();
                return false;
            }
            dxgi_format_ = DXGI_FORMAT_AYUV;
            nv_format_ = NV_ENC_BUFFER_FORMAT_AYUV;
        } else {
            if (!has_input_format(input_fmts, NV_ENC_BUFFER_FORMAT_NV12)) {
                unsupported = true;
                error = std::string("NVENC ") + codec_label + " NV12 hardware encode is not supported";
                close();
                return false;
            }
            dxgi_format_ = DXGI_FORMAT_NV12;
            nv_format_ = NV_ENC_BUFFER_FORMAT_NV12;
        }

        // 选择低延迟预设：优先 P4（画质与速度均衡），不可用则依次回退 P3 / P1。
        uint32_t preset_count = 0;
        std::vector<GUID> presets;
        if (fn_.nvEncGetEncodePresetCount(enc_, codec_guid, &preset_count) == NV_ENC_SUCCESS && preset_count > 0) {
            presets.resize(preset_count);
            uint32_t got_presets = 0;
            if (fn_.nvEncGetEncodePresetGUIDs(enc_, codec_guid, presets.data(), preset_count, &got_presets)
                == NV_ENC_SUCCESS) {
                presets.resize(got_presets);
            } else {
                presets.clear();
            }
        }
        GUID preset_guid = NV_ENC_PRESET_P4_GUID;
        if (!presets.empty() && !guid_in_list(presets, preset_guid)) {
            if (guid_in_list(presets, NV_ENC_PRESET_P3_GUID)) {
                preset_guid = NV_ENC_PRESET_P3_GUID;
            } else if (guid_in_list(presets, NV_ENC_PRESET_P1_GUID)) {
                preset_guid = NV_ENC_PRESET_P1_GUID;
            } else {
                preset_guid = presets.front();
            }
        }

        NV_ENC_PRESET_CONFIG preset_cfg{};
        preset_cfg.version = NV_ENC_PRESET_CONFIG_VER;
        preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;
        NVENCSTATUS st = fn_.nvEncGetEncodePresetConfigEx(enc_, codec_guid, preset_guid,
                                                          NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset_cfg);
        if (st != NV_ENC_SUCCESS) {
            unsupported = (st == NV_ENC_ERR_UNSUPPORTED_PARAM || st == NV_ENC_ERR_INVALID_PARAM);
            error = nvenc_error_string("nvEncGetEncodePresetConfigEx", st);
            close();
            return false;
        }

        const bool rfi_cap = query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_SUPPORT_REF_PIC_INVALIDATION) != 0;
        const bool multi_ref_cap = query_nvenc_cap(fn_, enc_, codec_guid, NV_ENC_CAPS_SUPPORT_MULTIPLE_REF_FRAMES) != 0;

        // 决定参考帧窗口：
        //   - H.264：DPB 最多 16 个参考帧，留 1 帧余量给当前重建/滑窗，最多 15；
        //   - HEVC：H.265 DPB 总上限 16（含正在编的当前帧），留 1 帧滑窗余量以确保距离 W 的锚点在编第 g+W 帧时仍在 DPB 内，最多 14；
        //   - AV1：AV1 DPB 共 8 个槽位（含当前帧），最多 6。
        uint32_t max_win = 1;
        if (rfi_cap && config.reference_window > 1) {
            if (config.codec == PF_CODEC_H264) {
                max_win = kMaxReferenceWindow; // 15
            } else if (config.codec == PF_CODEC_HEVC) {
                max_win = 14;
            } else if (config.codec == PF_CODEC_AV1) {
                max_win = 6;
            }
        }
        window_ = std::clamp<uint32_t>(config.reference_window, 1u, max_win);
        invalidation_ = rfi_cap && (window_ > 1);

        NV_ENC_CONFIG enc_cfg = preset_cfg.presetCfg;
        enc_cfg.version = NV_ENC_CONFIG_VER;
        enc_cfg.gopLength = NVENC_INFINITE_GOPLENGTH;
        enc_cfg.frameIntervalP = 1; // 零 B 帧，一帧进一帧出
        enc_cfg.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;

        const uint64_t bps64 =
            std::clamp<uint64_t>(static_cast<uint64_t>(config.bitrate_kbps != 0 ? config.bitrate_kbps : 20000u) * 1000ull,
                                 500'000ull, 800'000'000ull);
        const uint32_t bitrate_bps = static_cast<uint32_t>(bps64);
        enc_cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        apply_nvenc_rc_bitrate(enc_cfg.rcParams, bitrate_bps);
        enc_cfg.rcParams.enableLookahead = 0;
        enc_cfg.rcParams.zeroReorderDelay = 1;
        enc_cfg.rcParams.lowDelayKeyFrameScale = 2;
        enc_cfg.rcParams.enableAQ = 1;
        enc_cfg.rcParams.aqStrength = 2; // 轻度空间自适应量化：优先保护细文字边缘与暗部层次

        if (config.codec == PF_CODEC_H264) {
            enc_cfg.profileGUID =
                config.chroma_444 ? NV_ENC_H264_PROFILE_HIGH_444_GUID : NV_ENC_H264_PROFILE_HIGH_GUID;
            NV_ENC_CONFIG_H264 &h264 = enc_cfg.encodeCodecConfig.h264Config;
            h264.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            h264.repeatSPSPPS = 1;
            h264.disableSPSPPS = 0;
            h264.outputAUD = 0;
            h264.chromaFormatIDC = config.chroma_444 ? 3u : 1u;
            h264.separateColourPlaneFlag = 0;
            h264.level = NV_ENC_LEVEL_AUTOSELECT;
            h264.sliceMode = 0;
            h264.sliceModeData = 0;
            h264.inputBitDepth = NV_ENC_BIT_DEPTH_8;
            h264.outputBitDepth = NV_ENC_BIT_DEPTH_8;
            h264.maxNumRefFrames = invalidation_ ? std::min<uint32_t>(window_ + 1u, 16u) : 1u;
            h264.numRefL0 = multi_ref_cap ? NV_ENC_NUM_REF_FRAMES_1 : NV_ENC_NUM_REF_FRAMES_AUTOSELECT;
            fill_bt709_vui(h264.h264VUIParameters, config.chroma_444);
        } else if (config.codec == PF_CODEC_HEVC) {
            enc_cfg.profileGUID =
                config.chroma_444 ? NV_ENC_HEVC_PROFILE_FREXT_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
            NV_ENC_CONFIG_HEVC &hevc = enc_cfg.encodeCodecConfig.hevcConfig;
            hevc.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            hevc.repeatSPSPPS = 1;
            hevc.disableSPSPPS = 0;
            hevc.outputAUD = 0;
            hevc.chromaFormatIDC = config.chroma_444 ? 3u : 1u;
            hevc.level = NV_ENC_LEVEL_AUTOSELECT;
            hevc.sliceMode = 0;
            hevc.sliceModeData = 0;
            hevc.inputBitDepth = NV_ENC_BIT_DEPTH_8;
            hevc.outputBitDepth = NV_ENC_BIT_DEPTH_8;
            // HEVC DPB 包含正在编码的当前帧（+1），再多留 1 帧余量使距离正好等于 window_ 的旧帧仍在 DPB 内。
            hevc.maxNumRefFramesInDPB = invalidation_ ? std::min<uint32_t>(window_ + 2u, 16u) : 2u;
            hevc.numRefL0 = multi_ref_cap ? NV_ENC_NUM_REF_FRAMES_1 : NV_ENC_NUM_REF_FRAMES_AUTOSELECT;
            fill_bt709_vui(hevc.hevcVUIParameters, config.chroma_444);
        } else {
            enc_cfg.profileGUID = NV_ENC_AV1_PROFILE_MAIN_GUID;
            NV_ENC_CONFIG_AV1 &av1 = enc_cfg.encodeCodecConfig.av1Config;
            av1.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            av1.outputAnnexBFormat = 0; // 标准低开销 OBU 码流，匹配 D3D11VA / NVDEC 硬解
            av1.repeatSeqHdr = 1;
            av1.disableSeqHdr = 0;
            av1.chromaFormatIDC = 1;
            av1.level = NV_ENC_LEVEL_AV1_AUTOSELECT;
            av1.inputBitDepth = NV_ENC_BIT_DEPTH_8;
            av1.outputBitDepth = NV_ENC_BIT_DEPTH_8;
            av1.maxNumRefFramesInDPB = invalidation_ ? std::min<uint32_t>(window_ + 2u, 8u) : 2u;
            av1.numFwdRefs = multi_ref_cap ? NV_ENC_NUM_REF_FRAMES_1 : NV_ENC_NUM_REF_FRAMES_AUTOSELECT;
            av1.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
            av1.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
            av1.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT709;
            av1.colorRange = 0;
            av1.chromaSamplePosition = 1;
        }

        width_ = config.width;
        height_ = config.height;
        // NV12 要求宽高为偶数；AYUV 无奇偶限制，统一对齐到偶数兼容所有像素格式。
        tex_width_ = (config.width + 1u) & ~1u;
        tex_height_ = (config.height + 1u) & ~1u;
        fps_num_ = config.fps_num != 0 ? config.fps_num : 60u;
        fps_den_ = config.fps_den != 0 ? config.fps_den : 1u;
        codec_ = config.codec;
        chroma_444_ = config.chroma_444;

        NV_ENC_INITIALIZE_PARAMS init_params{};
        init_params.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init_params.encodeGUID = codec_guid;
        init_params.presetGUID = preset_guid;
        init_params.encodeWidth = width_;
        init_params.encodeHeight = height_;
        init_params.darWidth = width_;
        init_params.darHeight = height_;
        init_params.frameRateNum = fps_num_;
        init_params.frameRateDen = fps_den_;
        init_params.enableEncodeAsync = 0;
        init_params.enablePTD = 1;
        init_params.encodeConfig = &enc_cfg;
        init_params.maxEncodeWidth = tex_width_;
        init_params.maxEncodeHeight = tex_height_;
        init_params.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;

        init_params_ = init_params;
        enc_cfg_ = enc_cfg;
        init_params_.encodeConfig = &enc_cfg_;

        st = fn_.nvEncInitializeEncoder(enc_, &init_params_);
        if ((st == NV_ENC_ERR_INVALID_PARAM || st == NV_ENC_ERR_UNSUPPORTED_PARAM) && enc_cfg_.rcParams.enableAQ) {
            enc_cfg_.rcParams.enableAQ = 0;
            enc_cfg_.rcParams.aqStrength = 0;
            st = fn_.nvEncInitializeEncoder(enc_, &init_params_);
        }
        if (st != NV_ENC_SUCCESS) {
            unsupported = (st == NV_ENC_ERR_UNSUPPORTED_PARAM || st == NV_ENC_ERR_UNSUPPORTED_DEVICE);
            error = nvenc_error_string("nvEncInitializeEncoder", st);
            close();
            return false;
        }
        initialized_ = true;

        NV_ENC_CREATE_BITSTREAM_BUFFER bs{};
        bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        st = fn_.nvEncCreateBitstreamBuffer(enc_, &bs);
        if (st != NV_ENC_SUCCESS) {
            error = nvenc_error_string("nvEncCreateBitstreamBuffer", st);
            close();
            return false;
        }
        bitstream_buffer_ = bs.bitstreamBuffer;

        for (InputSlot &slot : slots_) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = tex_width_;
            td.Height = tex_height_;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = dxgi_format_;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &slot.texture);
            if (FAILED(hr)) {
                error = "CreateTexture2D(NVENC input) failed: " + hresult_string(hr);
                close();
                return false;
            }

            NV_ENC_REGISTER_RESOURCE reg{};
            reg.version = NV_ENC_REGISTER_RESOURCE_VER;
            reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
            reg.width = tex_width_;
            reg.height = tex_height_;
            reg.pitch = 0;
            reg.subResourceIndex = 0;
            reg.resourceToRegister = slot.texture.Get();
            reg.bufferFormat = nv_format_;
            reg.bufferUsage = NV_ENC_INPUT_IMAGE;
            st = fn_.nvEncRegisterResource(enc_, &reg);
            if (st != NV_ENC_SUCCESS) {
                error = nvenc_error_string("nvEncRegisterResource", st);
                close();
                return false;
            }
            slot.registered = reg.registeredResource;
        }

        log(PF_LOG_INFO, "encoder: NVIDIA NVENC %s%s, %ux%u @ %u/%u fps, %u kbps VBR, ref_window=%u (recovery=%s)",
            codec_label, chroma_444_ ? " 4:4:4 (AYUV)" : " (NV12)", width_, height_, fps_num_, fps_den_,
            bitrate_bps / 1000u, window_, invalidation_ ? "on" : "off");
        return true;
    }

    DXGI_FORMAT input_format() const override { return dxgi_format_; }

    bool begin_frame(ID3D11Texture2D *&target, std::string &error) override
    {
        if (enc_ == nullptr || !initialized_) {
            error = "NVENC encoder is not initialized";
            return false;
        }
        current_slot_ = &slots_[next_slot_ % slots_.size()];
        ++next_slot_;
        target = current_slot_->texture.Get();
        return true;
    }

    bool end_frame(const FrameRequest &request, EncodedFrame &out, std::string &error) override
    {
        out.data.clear();
        out.keyframe = false;
        out.base = request.id;

        if (current_slot_ == nullptr || current_slot_->registered == nullptr) {
            error = "end_frame called without begin_frame";
            return false;
        }
        InputSlot *slot = current_slot_;
        current_slot_ = nullptr;
        last_encoded_slot_ = slot;

        bool idr = request.keyframe || resync_ || references_.empty();
        if (!idr && request.recover) {
            if (!invalidate_after(request.last_good)) {
                idr = true;
            }
        }

        const Reference *target = nullptr;
        if (!idr) {
            for (size_t i = references_.size(); i-- > 0;) {
                if (references_[i].valid) {
                    target = &references_[i];
                    break;
                }
            }
            if (target == nullptr) {
                idr = true;
            }
        }

        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = slot->registered;
        NVENCSTATUS st = fn_.nvEncMapInputResource(enc_, &map);
        if (st != NV_ENC_SUCCESS) {
            error = nvenc_error_string("nvEncMapInputResource", st);
            return false;
        }

        const uint64_t ts = next_timestamp_++;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputWidth = width_;
        pic.inputHeight = height_;
        pic.inputPitch = width_;
        pic.encodePicFlags = idr ? (NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS) : 0u;
        pic.frameIdx = order_++;
        pic.inputTimeStamp = ts;
        pic.inputDuration = 0;
        pic.inputBuffer = map.mappedResource;
        pic.outputBitstream = bitstream_buffer_;
        pic.bufferFmt = map.mappedBufferFmt;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;

        st = fn_.nvEncEncodePicture(enc_, &pic);
        if (st == NV_ENC_ERR_NEED_MORE_INPUT) {
            fn_.nvEncUnmapInputResource(enc_, map.mappedResource);
            resync_ = true;
            return true;
        }
        if (st != NV_ENC_SUCCESS) {
            fn_.nvEncUnmapInputResource(enc_, map.mappedResource);
            error = nvenc_error_string("nvEncEncodePicture", st);
            return false;
        }

        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstream_buffer_;
        st = fn_.nvEncLockBitstream(enc_, &lock);
        if (st != NV_ENC_SUCCESS) {
            fn_.nvEncUnmapInputResource(enc_, map.mappedResource);
            error = nvenc_error_string("nvEncLockBitstream", st);
            return false;
        }

        const NV_ENC_PIC_TYPE pic_type = lock.pictureType;
        const auto *bytes = static_cast<const uint8_t *>(lock.bitstreamBufferPtr);
        const uint32_t byte_len = lock.bitstreamSizeInBytes;
        if (bytes != nullptr && byte_len > 0) {
            out.data.assign(bytes, bytes + byte_len);
        }
        fn_.nvEncUnlockBitstream(enc_, bitstream_buffer_);
        fn_.nvEncUnmapInputResource(enc_, map.mappedResource);

        if (out.data.empty()) {
            resync_ = true;
            return true;
        }

        const bool keyframe = (pic_type == NV_ENC_PIC_TYPE_IDR);
        resync_ = false;

        // 若请求了 IDR 却没拿到 IDR，或未请求 IDR 时编码器因为参考帧耗尽私自退化成非 IDR 的普通 I 帧
        // （非 IDR I 帧在 HEVC/H.264 下不会重置对端缺失帧后的 DPB/RPS），丢弃该帧并在下一帧强制发真正 IDR。
        if ((idr && !keyframe) || (!keyframe && (target == nullptr || pic_type == NV_ENC_PIC_TYPE_I))) {
            log(PF_LOG_WARNING, "nvenc: dropping frame %u (pic_type=%d, wanted_idr=%d); forcing IDR on next frame",
                request.id, static_cast<int>(pic_type), idr ? 1 : 0);
            out.data.clear();
            resync_ = true;
            return true;
        }

        out.keyframe = keyframe;
        if (keyframe) {
            references_.clear();
            out.base = request.id;
        } else {
            out.base = target->id;
        }
        references_.push_back({request.id, ts, true, false});
        if (references_.size() > window_) {
            references_.erase(references_.begin());
        }
        return true;
    }

    bool repeat_last_frame(const FrameRequest &request, EncodedFrame &out, std::string &error) override
    {
        if (enc_ == nullptr || !initialized_ || last_encoded_slot_ == nullptr
            || last_encoded_slot_->registered == nullptr) {
            return false;
        }
        current_slot_ = last_encoded_slot_;
        return end_frame(request, out, error);
    }

    uint32_t reference_window() const override { return window_; }

    bool can_recover() const override { return invalidation_; }

    bool set_bitrate_kbps(uint32_t bitrate_kbps) override
    {
        if (enc_ == nullptr || !initialized_ || fn_.nvEncReconfigureEncoder == nullptr) {
            return false;
        }
        const uint64_t bps64 =
            std::clamp<uint64_t>(static_cast<uint64_t>(bitrate_kbps) * 1000ull, 500'000ull, 800'000'000ull);
        const uint32_t bitrate_bps = static_cast<uint32_t>(bps64);
        NV_ENC_CONFIG next_cfg = enc_cfg_;
        apply_nvenc_rc_bitrate(next_cfg.rcParams, bitrate_bps);
        if (enc_cfg_.rcParams.averageBitRate == next_cfg.rcParams.averageBitRate
            && enc_cfg_.rcParams.maxBitRate == next_cfg.rcParams.maxBitRate
            && enc_cfg_.rcParams.vbvBufferSize == next_cfg.rcParams.vbvBufferSize) {
            return true;
        }

        NV_ENC_RECONFIGURE_PARAMS reconf{};
        reconf.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        reconf.reInitEncodeParams = init_params_;
        reconf.reInitEncodeParams.encodeConfig = &next_cfg;
        reconf.resetEncoder = 0; // 绝不重置参考帧 DPB
        reconf.forceIDR = 0;     // 绝不强发 IDR 关键帧

        const NVENCSTATUS st = fn_.nvEncReconfigureEncoder(enc_, &reconf);
        if (st != NV_ENC_SUCCESS) {
            log(PF_LOG_WARNING, "encoder: nvEncReconfigureEncoder(%u kbps) failed: %s", bitrate_kbps,
                nvenc_error_string("nvEncReconfigureEncoder", st).c_str());
            return false;
        }
        enc_cfg_ = next_cfg;
        init_params_.encodeConfig = &enc_cfg_;
        return true;
    }

    const char *name() const override { return "NVIDIA NVENC"; }

private:
    struct InputSlot {
        ComPtr<ID3D11Texture2D> texture;
        NV_ENC_REGISTERED_PTR registered = nullptr;
    };

    struct Reference {
        uint32_t id = 0;
        uint64_t timestamp = 0;
        bool valid = true;
        bool invalidated_in_hw = false;
    };

    bool invalidate_after(uint32_t last_good)
    {
        if (!invalidation_ || fn_.nvEncInvalidateRefFrames == nullptr) {
            return false;
        }
        size_t keep = references_.size();
        for (size_t i = references_.size(); i-- > 0;) {
            if (references_[i].valid && static_cast<int32_t>(last_good - references_[i].id) >= 0) {
                keep = i;
                break;
            }
        }
        if (keep == references_.size()) {
            return false;
        }
        for (size_t i = keep + 1; i < references_.size(); ++i) {
            references_[i].valid = false;
            if (!references_[i].invalidated_in_hw) {
                const NVENCSTATUS st = fn_.nvEncInvalidateRefFrames(enc_, references_[i].timestamp);
                if (st != NV_ENC_SUCCESS) {
                    if (st == NV_ENC_ERR_UNSUPPORTED_PARAM || st == NV_ENC_ERR_UNIMPLEMENTED) {
                        log(PF_LOG_WARNING, "nvenc: disabling reference invalidation (%s)",
                            nvenc_error_string("nvEncInvalidateRefFrames", st).c_str());
                        invalidation_ = false;
                    }
                    return false;
                }
                references_[i].invalidated_in_hw = true;
            }
        }
        return true;
    }

    void close()
    {
        current_slot_ = nullptr;
        last_encoded_slot_ = nullptr;
        if (enc_ != nullptr) {
            if (initialized_ && fn_.nvEncEncodePicture != nullptr) {
                NV_ENC_PIC_PARAMS eos{};
                eos.version = NV_ENC_PIC_PARAMS_VER;
                eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
                fn_.nvEncEncodePicture(enc_, &eos);
            }
            for (InputSlot &slot : slots_) {
                if (slot.registered != nullptr && fn_.nvEncUnregisterResource != nullptr) {
                    fn_.nvEncUnregisterResource(enc_, slot.registered);
                    slot.registered = nullptr;
                }
                slot.texture.Reset();
            }
            if (bitstream_buffer_ != nullptr && fn_.nvEncDestroyBitstreamBuffer != nullptr) {
                fn_.nvEncDestroyBitstreamBuffer(enc_, bitstream_buffer_);
                bitstream_buffer_ = nullptr;
            }
            if (fn_.nvEncDestroyEncoder != nullptr) {
                fn_.nvEncDestroyEncoder(enc_);
            }
            enc_ = nullptr;
        } else {
            for (InputSlot &slot : slots_) {
                slot.registered = nullptr;
                slot.texture.Reset();
            }
        }
        initialized_ = false;
        fn_ = {};
        if (nvlib_ != nullptr) {
            nvenc_free_functions(&nvlib_);
        }
        references_.clear();
        device_.Reset();
    }

    ComPtr<ID3D11Device> device_;
    NvencFunctions *nvlib_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST fn_{};
    NV_ENC_INITIALIZE_PARAMS init_params_{};
    NV_ENC_CONFIG enc_cfg_{};
    void *enc_ = nullptr;
    bool initialized_ = false;
    NV_ENC_OUTPUT_PTR bitstream_buffer_ = nullptr;
    std::array<InputSlot, kInputSlotCount> slots_{};
    size_t next_slot_ = 0;
    InputSlot *current_slot_ = nullptr;
    InputSlot *last_encoded_slot_ = nullptr;

    pf_codec codec_ = PF_CODEC_HEVC;
    bool chroma_444_ = false;
    DXGI_FORMAT dxgi_format_ = DXGI_FORMAT_NV12;
    NV_ENC_BUFFER_FORMAT nv_format_ = NV_ENC_BUFFER_FORMAT_NV12;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t tex_width_ = 0;
    uint32_t tex_height_ = 0;
    uint32_t fps_num_ = 60;
    uint32_t fps_den_ = 1;
    uint32_t window_ = 1;
    bool invalidation_ = false;
    bool resync_ = false;
    uint32_t order_ = 0;
    uint64_t next_timestamp_ = 1;
    std::vector<Reference> references_;
};

} // namespace

uint32_t probe_nvenc_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height)
{
    if (device == nullptr || width == 0 || height == 0) {
        return 0;
    }

    NvencFunctions *nvlib = nullptr;
    NV_ENCODE_API_FUNCTION_LIST fn{};
    void *enc = nullptr;
    bool unsupported = false;
    std::string error;
    if (!open_nvenc_session(device.Get(), nvlib, fn, enc, unsupported, error)) {
        return 0;
    }

    uint32_t mask = 0;
    uint32_t guid_count = 0;
    if (fn.nvEncGetEncodeGUIDCount(enc, &guid_count) == NV_ENC_SUCCESS && guid_count > 0) {
        std::vector<GUID> guids(guid_count);
        uint32_t got = 0;
        if (fn.nvEncGetEncodeGUIDs(enc, guids.data(), guid_count, &got) == NV_ENC_SUCCESS) {
            guids.resize(got);
            struct Entry {
                GUID guid;
                uint32_t bit_420;
                uint32_t bit_444;
            };
            const Entry entries[] = {
                {NV_ENC_CODEC_H264_GUID, net::kCodecBitH264, net::kCodecBitH264_444},
                {NV_ENC_CODEC_HEVC_GUID, net::kCodecBitHevc, net::kCodecBitHevc_444},
                {NV_ENC_CODEC_AV1_GUID, net::kCodecBitAv1, 0},
            };
            for (const Entry &e : entries) {
                if (!guid_in_list(guids, e.guid)) {
                    continue;
                }
                const int max_w = query_nvenc_cap(fn, enc, e.guid, NV_ENC_CAPS_WIDTH_MAX);
                const int max_h = query_nvenc_cap(fn, enc, e.guid, NV_ENC_CAPS_HEIGHT_MAX);
                const int min_w = std::max(query_nvenc_cap(fn, enc, e.guid, NV_ENC_CAPS_WIDTH_MIN), 64);
                const int min_h = std::max(query_nvenc_cap(fn, enc, e.guid, NV_ENC_CAPS_HEIGHT_MIN), 64);
                if ((max_w > 0 && static_cast<int>(width) > max_w)
                    || (max_h > 0 && static_cast<int>(height) > max_h)
                    || static_cast<int>(width) < min_w || static_cast<int>(height) < min_h) {
                    continue;
                }
                std::vector<NV_ENC_BUFFER_FORMAT> fmts;
                if (!query_supported_inputs(fn, enc, e.guid, fmts)) {
                    continue;
                }
                if (has_input_format(fmts, NV_ENC_BUFFER_FORMAT_NV12)) {
                    mask |= e.bit_420;
                }
                if (e.bit_444 != 0
                    && query_nvenc_cap(fn, enc, e.guid, NV_ENC_CAPS_SUPPORT_YUV444_ENCODE) != 0
                    && has_input_format(fmts, NV_ENC_BUFFER_FORMAT_AYUV)) {
                    mask |= e.bit_444;
                }
            }
        }
    }

    fn.nvEncDestroyEncoder(enc);
    nvenc_free_functions(&nvlib);
    return mask;
}

std::unique_ptr<VideoEncoder> create_nvenc_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                   bool &unsupported, std::string &error)
{
    auto encoder = std::make_unique<NvencEncoder>();
    if (!encoder->init(std::move(device), config, unsupported, error)) {
        return nullptr;
    }
    return encoder;
}

} // namespace pf::win
