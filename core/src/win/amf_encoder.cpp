#include "amf_encoder.h"

#include "../log.h"
#include "../net/control_protocol.h"
#include "hw_encoder.h"

#ifdef _MSC_VER
#  pragma warning(push)
#  pragma warning(disable : 4100 4263 4264)
#endif
#include <AMF/components/ColorSpace.h>
#include <AMF/components/Component.h>
#include <AMF/components/ComponentCaps.h>
#include <AMF/components/VideoEncoderAV1.h>
#include <AMF/components/VideoEncoderHEVC.h>
#include <AMF/components/VideoEncoderVCE.h>
#include <AMF/core/Factory.h>
#ifdef _MSC_VER
#  pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pf::win {

namespace {

const char *amf_result_name(AMF_RESULT res)
{
    switch (res) {
    case AMF_OK:
        return "OK";
    case AMF_FAIL:
        return "FAIL";
    case AMF_UNEXPECTED:
        return "UNEXPECTED";
    case AMF_ACCESS_DENIED:
        return "ACCESS_DENIED";
    case AMF_INVALID_ARG:
        return "INVALID_ARG";
    case AMF_OUT_OF_RANGE:
        return "OUT_OF_RANGE";
    case AMF_OUT_OF_MEMORY:
        return "OUT_OF_MEMORY";
    case AMF_INVALID_POINTER:
        return "INVALID_POINTER";
    case AMF_NO_INTERFACE:
        return "NO_INTERFACE";
    case AMF_NOT_IMPLEMENTED:
        return "NOT_IMPLEMENTED";
    case AMF_NOT_SUPPORTED:
        return "NOT_SUPPORTED";
    case AMF_NOT_FOUND:
        return "NOT_FOUND";
    case AMF_ALREADY_INITIALIZED:
        return "ALREADY_INITIALIZED";
    case AMF_NOT_INITIALIZED:
        return "NOT_INITIALIZED";
    case AMF_INVALID_FORMAT:
        return "INVALID_FORMAT";
    case AMF_WRONG_STATE:
        return "WRONG_STATE";
    case AMF_NO_DEVICE:
        return "NO_DEVICE";
    case AMF_DIRECTX_FAILED:
        return "DIRECTX_FAILED";
    case AMF_REPEAT:
        return "REPEAT";
    case AMF_INPUT_FULL:
        return "INPUT_FULL";
    case AMF_EOF:
        return "EOF";
    default:
        return "ERR";
    }
}

std::string amf_error_string(const char *what, AMF_RESULT res)
{
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s: AMF_%s (%d)", what, amf_result_name(res), static_cast<int>(res));
    return buf;
}

bool load_amf_factory(HMODULE &out_dll, amf::AMFFactory *&out_factory, bool &unsupported, std::string &error)
{
    out_dll = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (out_dll == nullptr) {
        unsupported = true;
        error = "amfrt64.dll not found in System32";
        return false;
    }

    auto init_fn = reinterpret_cast<AMFInit_Fn>(GetProcAddress(out_dll, AMF_INIT_FUNCTION_NAME));
    auto ver_fn = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(out_dll, AMF_QUERY_VERSION_FUNCTION_NAME));
    if (init_fn == nullptr) {
        FreeLibrary(out_dll);
        out_dll = nullptr;
        unsupported = true;
        error = "AMFInit entry point missing in amfrt64.dll";
        return false;
    }

    amf_uint64 runtime_ver = AMF_FULL_VERSION;
    if (ver_fn != nullptr) {
        ver_fn(&runtime_ver);
    }

    AMF_RESULT res = init_fn(AMF_FULL_VERSION, &out_factory);
    if (res != AMF_OK && runtime_ver != 0 && runtime_ver != AMF_FULL_VERSION) {
        res = init_fn(runtime_ver, &out_factory);
    }
    if (res != AMF_OK || out_factory == nullptr) {
        FreeLibrary(out_dll);
        out_dll = nullptr;
        out_factory = nullptr;
        unsupported = true;
        error = amf_error_string("AMFInit", res);
        return false;
    }
    return true;
}

bool check_component_hw_caps(amf::AMFComponent *comp, uint32_t width, uint32_t height, std::string &why)
{
    amf::AMFCapsPtr caps;
    AMF_RESULT res = comp->GetCaps(&caps);
    if (res != AMF_OK || caps == nullptr) {
        why = amf_error_string("GetCaps", res);
        return false;
    }
    if (caps->GetAccelerationType() != amf::AMF_ACCEL_HARDWARE) {
        why = "component is not hardware-accelerated (refusing non-hardware AMF path)";
        return false;
    }
    amf::AMFIOCapsPtr in_caps;
    if (caps->GetInputCaps(&in_caps) == AMF_OK && in_caps != nullptr) {
        amf_int32 min_w = 0, max_w = 0, min_h = 0, max_h = 0;
        in_caps->GetWidthRange(&min_w, &max_w);
        in_caps->GetHeightRange(&min_h, &max_h);
        if ((max_w > 0 && static_cast<amf_int32>(width) > max_w)
            || (max_h > 0 && static_cast<amf_int32>(height) > max_h)
            || static_cast<amf_int32>(width) < min_w || static_cast<amf_int32>(height) < min_h) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "resolution %ux%u outside AMF hardware range (%dx%d..%dx%d)", width,
                          height, static_cast<int>(min_w), static_cast<int>(min_h), static_cast<int>(max_w),
                          static_cast<int>(max_h));
            why = msg;
            return false;
        }
        bool nv12_supported = false;
        const amf_int32 fmt_count = in_caps->GetNumOfFormats();
        for (amf_int32 i = 0; i < fmt_count; ++i) {
            amf::AMF_SURFACE_FORMAT fmt = amf::AMF_SURFACE_UNKNOWN;
            amf_bool native = false;
            if (in_caps->GetFormatAt(i, &fmt, &native) == AMF_OK && fmt == amf::AMF_SURFACE_NV12) {
                nv12_supported = true;
                break;
            }
        }
        if (fmt_count > 0 && !nv12_supported) {
            why = "AMF hardware encoder does not accept NV12 input";
            return false;
        }
    }
    return true;
}

uint32_t query_max_ltr_slots(amf::AMFComponent *comp, pf_codec codec)
{
    if (codec == PF_CODEC_AV1) {
        amf::AMFCapsPtr caps;
        if (comp->GetCaps(&caps) == AMF_OK && caps != nullptr) {
            amf_int64 max_ltr = 0;
            if (caps->GetProperty(AMF_VIDEO_ENCODER_AV1_CAP_MAX_NUM_LTR_FRAMES, &max_ltr) == AMF_OK && max_ltr > 1) {
                return static_cast<uint32_t>(std::min<amf_int64>(max_ltr, 6));
            }
        }
    }
    const wchar_t *prop_name = (codec == PF_CODEC_H264) ? AMF_VIDEO_ENCODER_MAX_LTR_FRAMES
        : (codec == PF_CODEC_HEVC)                      ? AMF_VIDEO_ENCODER_HEVC_MAX_LTR_FRAMES
                                                        : AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES;
    const amf::AMFPropertyInfo *info = nullptr;
    if (comp->GetPropertyInfo(prop_name, &info) == AMF_OK && info != nullptr
        && info->maxValue.type == amf::AMF_VARIANT_INT64 && info->maxValue.int64Value > 1) {
        const amf_int64 raw_max = info->maxValue.int64Value;
        if (codec == PF_CODEC_HEVC) {
            // 1) AMF HEVC 的 HevcMarkCurrentWithLTRIndex 默认值为 0（传 0 会被驱动视为不标记 LTR），
            //    因此 HEVC 使用 1..window_ 的 1-based 槽位，申请 HevcMaxOfLTRFrames = window_ + 1。
            // 2) AMD VCN HEVC 硬件编码器在 SPS 中固定输出 log2_max_pic_order_cnt_lsb_minus4 = 0（MaxPicOrderCntLsb = 16）；
            //    按 ITU-T H.265 §8.3.1 公式 (8-1)，丢包跨度必须严格小于 MaxPicOrderCntLsb / 2 = 8 才不会导致解码端 PicOrderCntMsb 回卷误判 Duplicate POC，
            //    且窗口 <= 7 可确保所有驻留 LTR 帧距当前帧均 < 16、poc_lsb 绝不模 16 碰撞。
            return raw_max >= 3 ? static_cast<uint32_t>(std::min<amf_int64>(raw_max - 1, 7)) : 0u;
        }
        if (codec == PF_CODEC_AV1) {
            return static_cast<uint32_t>(std::min<amf_int64>(raw_max, 6));
        }
        return static_cast<uint32_t>(std::min<amf_int64>(raw_max, 12));
    }
    return 0;
}

void polite_wait(int64_t start_us, int64_t spin_budget_us)
{
    if (now_us() - start_us < spin_budget_us) {
        if (!SwitchToThread()) {
            YieldProcessor();
        }
    } else {
        Sleep(1);
    }
}

// 同步 1-in-1-out 模式下双缓冲即可满足转换与编码流水，避免多预占 2 张 NV12 显存纹理。
constexpr size_t kInputSlotCount = 2;

class AmfEncoder final : public VideoEncoder {
public:
    ~AmfEncoder() override { close(); }

    bool init(ComPtr<ID3D11Device> device, const EncoderConfig &config, bool &unsupported, std::string &error)
    {
        unsupported = false;
        if (device == nullptr || config.width == 0 || config.height == 0) {
            error = "invalid encoder dimensions or D3D11 device";
            return false;
        }
        std::string adapter_name;
        if (get_d3d11_device_vendor_id(device.Get(), &adapter_name) != 0x1002) {
            unsupported = true;
            error = "D3D11 adapter '" + adapter_name + "' is not an AMD GPU";
            return false;
        }
        if (config.chroma_444) {
            // AMD AMF SDK（VCE / VCN 硬件编码器）在 H.264 / HEVC / AV1 上均无 4:4:4 profile，绝不退回软编。
            unsupported = true;
            error = "AMD AMF hardware encoder does not support YUV 4:4:4";
            return false;
        }

        const wchar_t *comp_id = nullptr;
        const char *codec_label = nullptr;
        switch (config.codec) {
        case PF_CODEC_H264:
            comp_id = AMFVideoEncoderVCE_AVC;
            codec_label = "H.264";
            break;
        case PF_CODEC_HEVC:
            comp_id = AMFVideoEncoder_HEVC;
            codec_label = "HEVC";
            break;
        case PF_CODEC_AV1:
            comp_id = AMFVideoEncoder_AV1;
            codec_label = "AV1";
            break;
        default:
            unsupported = true;
            error = "unknown video codec";
            return false;
        }

        device_ = std::move(device);
        ComPtr<ID3D11DeviceContext> ctx;
        device_->GetImmediateContext(&ctx);
        ComPtr<ID3D11Multithread> mt;
        if (ctx && SUCCEEDED(ctx.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        if (!load_amf_factory(dll_, factory_, unsupported, error)) {
            close();
            return false;
        }

        AMF_RESULT res = factory_->CreateContext(&context_);
        if (res != AMF_OK || context_ == nullptr) {
            error = amf_error_string("AMFFactory::CreateContext", res);
            close();
            return false;
        }
        res = context_->InitDX11(device_.Get());
        if (res != AMF_OK) {
            unsupported = true;
            error = amf_error_string("AMFContext::InitDX11", res);
            close();
            return false;
        }

        res = factory_->CreateComponent(context_, comp_id, &encoder_);
        if (res != AMF_OK || encoder_ == nullptr) {
            unsupported = true;
            error = std::string("AMD GPU does not support AMF ") + codec_label + " ("
                + amf_error_string("CreateComponent", res) + ")";
            close();
            return false;
        }

        if (!check_component_hw_caps(encoder_, config.width, config.height, error)) {
            unsupported = true;
            close();
            return false;
        }

        width_ = config.width;
        height_ = config.height;
        tex_width_ = (config.width + 1u) & ~1u;
        tex_height_ = (config.height + 1u) & ~1u;
        fps_num_ = config.fps_num != 0 ? config.fps_num : 60u;
        fps_den_ = config.fps_den != 0 ? config.fps_den : 1u;
        codec_ = config.codec;

        const amf_int64 bitrate_bps = static_cast<amf_int64>(std::clamp<uint64_t>(
            static_cast<uint64_t>(config.bitrate_kbps != 0 ? config.bitrate_kbps : 20000u) * 1000ull, 500'000ull,
            800'000'000ull));

        // 优先尝试开启基于 LTR 环与输出掩码回读校验的参考帧失效；若当前高分辨率（如 2560x1600 / 4K）受协议级 DPB 帧数限制，
        // 自动逐档下探可用的最大 LTR 窗口，仅在驱动完全不支持 LTR 时回退到无 LTR 的单参考帧模式。
        const uint32_t max_ltr = (config.reference_window > 1) ? query_max_ltr_slots(encoder_, codec_) : 0u;
        const uint32_t desired_ltr = (max_ltr >= 2) ? std::min<uint32_t>(config.reference_window, max_ltr) : 0u;

        std::vector<uint32_t> ltr_candidates;
        if (desired_ltr >= 2) {
            ltr_candidates.push_back(desired_ltr);
            for (uint32_t step : {10u, 8u, 6u, 4u, 2u}) {
                if (step < desired_ltr) {
                    ltr_candidates.push_back(step);
                }
            }
        }
        ltr_candidates.push_back(0u);

        bool initialized = false;
        for (size_t idx = 0; idx < ltr_candidates.size(); ++idx) {
            if (idx > 0) {
                encoder_->Terminate();
                encoder_ = nullptr;
                res = factory_->CreateComponent(context_, comp_id, &encoder_);
                if (res != AMF_OK || encoder_ == nullptr) {
                    error = amf_error_string("CreateComponent(retry)", res);
                    close();
                    return false;
                }
            }
            const uint32_t req_ltr = ltr_candidates[idx];
            uint32_t effective_ltr = 0;
            if (configure_and_init(bitrate_bps, req_ltr, effective_ltr, unsupported, error)) {
                if (req_ltr >= 2 && effective_ltr >= 2) {
                    window_ = effective_ltr;
                    invalidation_ = true;
                } else {
                    window_ = 1;
                    invalidation_ = false;
                }
                initialized = true;
                break;
            }
            if (unsupported) {
                close();
                return false;
            }
        }
        if (!initialized) {
            close();
            return false;
        }

        // 分配两张应用侧 D3D11 NV12 显存纹理并验证 CreateSurfaceFromDX11Native 零拷贝封装是否被驱动接受。
        own_textures_ = true;
        for (ComPtr<ID3D11Texture2D> &tex : textures_) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = tex_width_;
            td.Height = tex_height_;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_NV12;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex))) {
                own_textures_ = false;
                break;
            }
            amf::AMFSurfacePtr probe_surf;
            if (context_->CreateSurfaceFromDX11Native(tex.Get(), &probe_surf, nullptr) != AMF_OK
                || probe_surf == nullptr) {
                own_textures_ = false;
                break;
            }
        }
        if (!own_textures_) {
            for (ComPtr<ID3D11Texture2D> &tex : textures_) {
                tex.Reset();
            }
            log(PF_LOG_WARNING,
                "amf: driver rejected application-owned D3D11 NV12 surface; using AMF AllocSurface(DX11) per frame");
        }

        log(PF_LOG_INFO, "encoder: AMD AMF %s (NV12), %ux%u @ %u/%u fps, %lld kbps VBR, ref_window=%u (recovery=%s)",
            codec_label, width_, height_, fps_num_, fps_den_, static_cast<long long>(bitrate_bps / 1000), window_,
            invalidation_ ? "on (LTR verified)" : "off");
        return true;
    }

    bool begin_frame(ID3D11Texture2D *&target, std::string &error) override
    {
        target = nullptr;
        pending_surface_ = nullptr;
        if (encoder_ == nullptr || context_ == nullptr) {
            error = "AMF encoder is not initialized";
            return false;
        }

        if (own_textures_) {
            ID3D11Texture2D *tex = textures_[next_slot_++ % textures_.size()].Get();
            const AMF_RESULT res = context_->CreateSurfaceFromDX11Native(tex, &pending_surface_, nullptr);
            if (res != AMF_OK || pending_surface_ == nullptr) {
                error = amf_error_string("CreateSurfaceFromDX11Native", res);
                return false;
            }
            target = tex;
            return true;
        }

        const AMF_RESULT res =
            context_->AllocSurface(amf::AMF_MEMORY_DX11, amf::AMF_SURFACE_NV12, static_cast<amf_int32>(tex_width_),
                                   static_cast<amf_int32>(tex_height_), &pending_surface_);
        if (res != AMF_OK || pending_surface_ == nullptr) {
            error = amf_error_string("AMFContext::AllocSurface(DX11)", res);
            return false;
        }
        amf::AMFPlane *plane = pending_surface_->GetPlaneAt(0);
        target = plane != nullptr ? static_cast<ID3D11Texture2D *>(plane->GetNative()) : nullptr;
        if (target == nullptr) {
            pending_surface_ = nullptr;
            error = "AMF DX11 surface returned null ID3D11Texture2D";
            return false;
        }
        return true;
    }

    bool end_frame(const FrameRequest &request, EncodedFrame &out, std::string &error) override
    {
        out.data.clear();
        out.keyframe = false;
        out.base = request.id;

        if (pending_surface_ == nullptr) {
            error = "end_frame called without begin_frame";
            return false;
        }
        amf::AMFSurfacePtr surface = std::move(pending_surface_);
        pending_surface_ = nullptr;

        if (tex_width_ != width_ || tex_height_ != height_) {
            surface->SetCrop(0, 0, static_cast<amf_int32>(width_), static_cast<amf_int32>(height_));
        }
        // AMF 时间戳单位为 100 ns（10 MHz）。
        const amf_pts pts = static_cast<amf_pts>((order_ * 10'000'000ull * fps_den_) / fps_num_);
        const amf_pts dur = static_cast<amf_pts>((10'000'000ull * fps_den_) / fps_num_);
        surface->SetPts(pts);
        surface->SetDuration(dur);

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

        uint32_t mark_slot = 0;
        uint32_t next_cursor_after = next_ltr_slot_;
        if (invalidation_) {
            if (idr) {
                mark_slot = uses_one_based_ltr() ? 1u : 0u;
                next_cursor_after = 1u;
            } else {
                // 选择下一个 LTR 槽位；若与本帧正在参考的 target->ltr_slot 冲突（如丢包恢复跳跃后），
                // 自动顺延一格，避免恢复帧自身也在网损中丢失时把仅存的 last_good 参考槽位覆盖掉。
                uint32_t cursor = next_ltr_slot_;
                for (uint32_t tries = 0; tries < window_; ++tries) {
                    const uint32_t candidate = (cursor % window_) + (uses_one_based_ltr() ? 1u : 0u);
                    ++cursor;
                    mark_slot = candidate;
                    if (target == nullptr || candidate != target->ltr_slot) {
                        break;
                    }
                }
                next_cursor_after = cursor;
            }
        }
        apply_frame_properties(surface, idr, invalidation_, mark_slot, target);

        const int64_t submit_start_us = now_us();
        AMF_RESULT res = AMF_INPUT_FULL;
        while (true) {
            res = encoder_->SubmitInput(surface);
            if (res != AMF_INPUT_FULL && res != AMF_REPEAT) {
                break;
            }
            if (now_us() - submit_start_us > 250'000) {
                break;
            }
            polite_wait(submit_start_us, 1500);
        }
        surface = nullptr;
        if (res != AMF_OK) {
            error = amf_error_string("AMFComponent::SubmitInput", res);
            return false;
        }
        ++order_;

        const int64_t query_start_us = now_us();
        amf::AMFDataPtr data;
        while (true) {
            res = encoder_->QueryOutput(&data);
            if (res == AMF_OK && data != nullptr) {
                break;
            }
            if (res != AMF_REPEAT) {
                error = amf_error_string("AMFComponent::QueryOutput", res);
                return false;
            }
            if (now_us() - query_start_us > 500'000) {
                break;
            }
            polite_wait(query_start_us, 1500);
        }
        if (data == nullptr) {
            resync_ = true;
            return true;
        }

        amf::AMFBufferPtr buffer(data);
        if (buffer == nullptr || buffer->GetNative() == nullptr || buffer->GetSize() == 0) {
            resync_ = true;
            return true;
        }

        const bool keyframe = is_output_keyframe(buffer);
        resync_ = false;

        const char *problem = nullptr;
        if (idr && !keyframe) {
            problem = "AMF encoder did not produce the requested keyframe";
        } else if (!keyframe && target == nullptr) {
            problem = "first AMF frame is not a keyframe";
        } else if (invalidation_ && !verify_ltr_readback(buffer, keyframe, mark_slot, target, problem)) {
            disable_invalidation(problem);
            const bool all_valid =
                std::all_of(references_.begin(), references_.end(), [](const Reference &r) { return r.valid; });
            if (keyframe || all_valid) {
                problem = nullptr;
            }
        }
        if (problem != nullptr) {
            log(PF_LOG_WARNING, "amf: dropping frame %u (%s); forcing keyframe next", request.id, problem);
            resync_ = true;
            return true;
        }

        const auto *bytes = static_cast<const uint8_t *>(buffer->GetNative());
        const size_t byte_len = buffer->GetSize();
        out.data.assign(bytes, bytes + byte_len);
        out.keyframe = keyframe;
        if (keyframe) {
            references_.clear();
            const uint32_t idr_slot = invalidation_ ? mark_slot : 0u;
            next_ltr_slot_ = 1u;
            out.base = request.id;
            references_.push_back({request.id, idr_slot, true});
        } else {
            out.base = target->id;
            if (invalidation_) {
                next_ltr_slot_ = next_cursor_after;
                // 若同一个 LTR 槽位在窗口里被复用覆盖，把旧持有者标为失效。
                for (Reference &r : references_) {
                    if (r.ltr_slot == mark_slot) {
                        r.valid = false;
                    }
                }
            }
            references_.push_back({request.id, mark_slot, true});
            if (references_.size() > window_) {
                references_.erase(references_.begin());
            }
        }
        return true;
    }

    uint32_t reference_window() const override { return window_; }

    bool can_recover() const override { return invalidation_; }

    bool has_fixed_input_pool() const override { return own_textures_; }

    bool set_bitrate_kbps(uint32_t bitrate_kbps) override
    {
        if (encoder_ == nullptr) {
            return false;
        }
        const amf_int64 bitrate_bps = static_cast<amf_int64>(
            std::clamp<uint64_t>(static_cast<uint64_t>(bitrate_kbps) * 1000ull, 500'000ull, 800'000'000ull));
        AMF_RESULT r1 = AMF_FAIL;
        AMF_RESULT r2 = AMF_FAIL;
        if (codec_ == PF_CODEC_H264) {
            r1 = encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate_bps);
            r2 = encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate_bps);
        } else if (codec_ == PF_CODEC_HEVC) {
            r1 = encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bitrate_bps);
            r2 = encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bitrate_bps);
        } else {
            r1 = encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, bitrate_bps);
            r2 = encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_PEAK_BITRATE, bitrate_bps);
        }
        return r1 == AMF_OK && r2 == AMF_OK;
    }

    const char *name() const override { return "AMD AMF"; }

private:
    struct Reference {
        uint32_t id = 0;
        uint32_t ltr_slot = 0;
        bool valid = true;
    };

    bool uses_one_based_ltr() const { return codec_ == PF_CODEC_HEVC; }

    bool configure_and_init(amf_int64 bitrate_bps, uint32_t ltr_frames, uint32_t &out_effective_ltr, bool &unsupported,
                            std::string &error)
    {
        out_effective_ltr = 0;
        const AMFSize frame_size = AMFConstructSize(static_cast<amf_int32>(width_), static_cast<amf_int32>(height_));
        const AMFRate frame_rate = AMFConstructRate(fps_num_, fps_den_);

        if (codec_ == PF_CODEC_H264) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_PROFILE, static_cast<amf_int64>(AMF_VIDEO_ENCODER_PROFILE_HIGH));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, frame_size);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_SCANTYPE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_SCANTYPE_PROGRESSIVE));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_CONSECUTIVE_BPICTURES, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_ADAPTIVE_MINIGOP, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_PREENCODE_ENABLE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_PREENCODE_DISABLED));
            if (encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR))
                != AMF_OK) {
                encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR));
            }
            encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_FULL_RANGE_COLOR, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, static_cast<amf_int64>(50));
            if (ltr_frames >= 2) {
                if (encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, static_cast<amf_int64>(ltr_frames))
                    != AMF_OK) {
                    return false;
                }
                encoder_->SetProperty(AMF_VIDEO_ENCODER_LTR_MODE,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_LTR_MODE_KEEP_UNUSED));
                encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(ltr_frames));
            } else {
                encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, static_cast<amf_int64>(0));
                encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            }
        } else if (codec_ == PF_CODEC_HEVC) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TIER,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_TIER_MAIN));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, frame_size);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PRE_ANALYSIS_ENABLE, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PREENCODE_ENABLE, false);
            if (encoder_->SetProperty(
                    AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                    static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR))
                != AMF_OK) {
                encoder_->SetProperty(
                    AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                    static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR));
            }
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NOMINAL_RANGE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_NOMINAL_RANGE_STUDIO));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, static_cast<amf_int64>(50));
            if (ltr_frames >= 2) {
                // HEVC 使用 1..ltr_frames 槽位（规避 0 号槽位与属性默认值 0 冲突），申请 ltr_frames + 1 个 LTR 槽。
                const amf_int64 hevc_ltr_count = static_cast<amf_int64>(ltr_frames + 1u);
                if (encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_LTR_FRAMES, hevc_ltr_count) != AMF_OK) {
                    return false;
                }
                encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_LTR_MODE,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_LTR_MODE_KEEP_UNUSED));
                const amf_int64 hevc_max_refs = std::min<amf_int64>(hevc_ltr_count + 2, 16);
                encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, hevc_max_refs);
            } else {
                encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_LTR_FRAMES, static_cast<amf_int64>(0));
                encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            }
        } else {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_USAGE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_PROFILE_MAIN));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_COLOR_BIT_DEPTH, static_cast<amf_int64>(AMF_COLOR_BIT_DEPTH_8));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMESIZE, frame_size);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE,
                                  static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE_LOWEST_LATENCY));
            if (encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE_NO_RESTRICTIONS))
                != AMF_OK) {
                encoder_->SetProperty(
                    AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE,
                    static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE_64X16_1080P_CODED_1082));
            }
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_PRE_ANALYSIS_ENABLE, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_PREENCODE, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_MAX_CONSECUTIVE_BPICTURES, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_ADAPTIVE_MINIGOP, false);
            if (encoder_->SetProperty(
                    AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD,
                    static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR))
                != AMF_OK) {
                encoder_->SetProperty(
                    AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD,
                    static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR));
            }
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_NOMINAL_RANGE, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_QUERY_TIMEOUT, static_cast<amf_int64>(50));
            if (ltr_frames >= 2) {
                if (encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES, static_cast<amf_int64>(ltr_frames))
                    != AMF_OK) {
                    return false;
                }
                encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_LTR_MODE,
                                      static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_LTR_MODE_KEEP_UNUSED));
                encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_MAX_NUM_REFRAMES, static_cast<amf_int64>(ltr_frames));
            } else {
                encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES, static_cast<amf_int64>(0));
                encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
            }
        }

        const AMF_RESULT res =
            encoder_->Init(amf::AMF_SURFACE_NV12, static_cast<amf_int32>(tex_width_), static_cast<amf_int32>(tex_height_));
        if (res != AMF_OK) {
            unsupported = (res == AMF_NOT_SUPPORTED || res == AMF_INVALID_FORMAT || res == AMF_NO_DEVICE);
            error = amf_error_string("AMFComponent::Init", res);
            return false;
        }

        if (ltr_frames >= 2) {
            const wchar_t *max_ltr_prop = (codec_ == PF_CODEC_H264) ? AMF_VIDEO_ENCODER_MAX_LTR_FRAMES
                : (codec_ == PF_CODEC_HEVC)                         ? AMF_VIDEO_ENCODER_HEVC_MAX_LTR_FRAMES
                                                                    : AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES;
            amf_int64 actual_ltr = 0;
            if (encoder_->GetProperty(max_ltr_prop, &actual_ltr) == AMF_OK && actual_ltr > 0) {
                const uint32_t usable = uses_one_based_ltr()
                    ? (actual_ltr >= 2 ? static_cast<uint32_t>(actual_ltr - 1) : 0u)
                    : static_cast<uint32_t>(actual_ltr);
                out_effective_ltr = std::min<uint32_t>(ltr_frames, usable);
            } else {
                out_effective_ltr = ltr_frames;
            }
            if (out_effective_ltr < 2) {
                return false;
            }
        }

        // Init 之后再确认设置全部动态速率与 GOP 属性（防止某些驱动在 Init 时覆盖动态默认值）。
        if (codec_ == PF_CODEC_H264) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_SLICES_PER_FRAME, static_cast<amf_int64>(1));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
        } else if (codec_ == PF_CODEC_HEVC) {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_SLICES_PER_FRAME, static_cast<amf_int64>(1));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
        } else {
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, frame_rate);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_PEAK_BITRATE, bitrate_bps);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_B_PIC_PATTERN, static_cast<amf_int64>(0));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_GOP_SIZE, static_cast<amf_int64>(0));
            encoder_->SetProperty(
                AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE,
                static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE_KEY_FRAME_ALIGNED));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_SKIP_FRAME, false);
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_INPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PROFILE,
                                  static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_INPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PRIMARIES,
                                  static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_INPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
            encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_TRANSFER_CHARACTERISTIC,
                                  static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
        }
        return true;
    }

    void apply_frame_properties(amf::AMFSurface *surface, bool idr, bool use_ltr, uint32_t mark_slot,
                                const Reference *target)
    {
        if (codec_ == PF_CODEC_H264) {
            if (idr) {
                surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR));
                surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
                surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
                if (use_ltr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                }
            } else {
                surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_PICTURE_TYPE_P));
                if (use_ltr && target != nullptr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                    surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_LTR_REFERENCE_BITFIELD,
                                         static_cast<amf_int64>(1ll << target->ltr_slot));
                }
            }
        } else if (codec_ == PF_CODEC_HEVC) {
            if (idr) {
                surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR));
                surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
                if (use_ltr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                }
            } else {
                surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_P));
                if (use_ltr && target != nullptr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                    surface->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_LTR_REFERENCE_BITFIELD,
                                         static_cast<amf_int64>(1ll << target->ltr_slot));
                }
            }
        } else {
            if (idr) {
                surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE_KEY));
                surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_INSERT_SEQUENCE_HEADER, true);
                if (use_ltr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_AV1_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                }
            } else {
                surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE,
                                     static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE_NONE));
                if (use_ltr && target != nullptr) {
                    surface->SetProperty(AMF_VIDEO_ENCODER_AV1_MARK_CURRENT_WITH_LTR_INDEX,
                                         static_cast<amf_int64>(mark_slot));
                    surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_LTR_REFERENCE_BITFIELD,
                                         static_cast<amf_int64>(1ll << target->ltr_slot));
                }
            }
        }
    }

    bool is_output_keyframe(amf::AMFBuffer *buffer) const
    {
        amf_int64 dtype = -1;
        if (codec_ == PF_CODEC_H264) {
            if (buffer->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &dtype) == AMF_OK) {
                return dtype == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR;
            }
        } else if (codec_ == PF_CODEC_HEVC) {
            if (buffer->GetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE, &dtype) == AMF_OK) {
                return dtype == AMF_VIDEO_ENCODER_HEVC_OUTPUT_DATA_TYPE_IDR;
            }
        } else {
            if (buffer->GetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE, &dtype) == AMF_OK) {
                return dtype == AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE_KEY;
            }
        }
        return false;
    }

    bool verify_ltr_readback(amf::AMFBuffer *buffer, bool keyframe, uint32_t expected_mark_slot,
                             const Reference *target, const char *&problem) const
    {
        const wchar_t *marked_prop = (codec_ == PF_CODEC_H264) ? AMF_VIDEO_ENCODER_OUTPUT_MARKED_LTR_INDEX
            : (codec_ == PF_CODEC_HEVC)                        ? AMF_VIDEO_ENCODER_HEVC_OUTPUT_MARKED_LTR_INDEX
                                                               : AMF_VIDEO_ENCODER_AV1_OUTPUT_MARKED_LTR_INDEX;
        const wchar_t *ref_prop = (codec_ == PF_CODEC_H264) ? AMF_VIDEO_ENCODER_OUTPUT_REFERENCED_LTR_INDEX_BITFIELD
            : (codec_ == PF_CODEC_HEVC)                     ? AMF_VIDEO_ENCODER_HEVC_OUTPUT_REFERENCED_LTR_INDEX_BITFIELD
                                                            : AMF_VIDEO_ENCODER_AV1_OUTPUT_REFERENCED_LTR_INDEX_BITFIELD;

        amf_int64 marked = -1;
        if (buffer->GetProperty(marked_prop, &marked) != AMF_OK) {
            problem = "AMF runtime did not report MarkedLTRIndex";
            return false;
        }
        if (marked < 0 || marked == 0xFFFFFFFFll || marked == 0xFFFFll
            || marked != static_cast<amf_int64>(expected_mark_slot)) {
            problem = "AMF runtime did not mark the requested LTR slot";
            return false;
        }
        if (!keyframe) {
            amf_int64 ref_val = 0;
            if (buffer->GetProperty(ref_prop, &ref_val) != AMF_OK) {
                problem = "AMF runtime did not report ReferencedLTRIndexBitfield";
                return false;
            }
            const amf_int64 expected_bit = static_cast<amf_int64>(1) << target->ltr_slot;
            // AMF HEVC 运行时（如 amfrt64.dll 1.4.26）在 HevcReferencedLTRIndexBitfield 属性里返回的是所引用的 LTR 槽位编号，
            // 而不是位掩码 (1 << slot)；由于 HEVC 统一采用 1..window_ 的非零槽位，同时兼容两种表示且绝不会误判未引用值。
            const bool ref_ok = (ref_val == expected_bit)
                || (codec_ == PF_CODEC_HEVC && target->ltr_slot >= 1
                    && ref_val == static_cast<amf_int64>(target->ltr_slot));
            if (!ref_ok) {
                problem = "AMF runtime did not obey ForceLTRReferenceBitfield";
                return false;
            }
        }
        return true;
    }

    void disable_invalidation(const char *why)
    {
        if (!invalidation_) {
            return;
        }
        log(PF_LOG_WARNING, "amf: disabling LTR reference invalidation (%s); falling back to keyframe recovery", why);
        invalidation_ = false;
        window_ = 1;
        if (references_.size() > 1) {
            references_.erase(references_.begin(), references_.end() - 1);
        }
    }

    bool invalidate_after(uint32_t last_good)
    {
        if (!invalidation_) {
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
        }
        return true;
    }

    void close()
    {
        // 严格顺序：先释放所有 AMF COM/智能指针，最后再卸载 amfrt64.dll，避免智能指针析构调进已卸载 DLL。
        pending_surface_ = nullptr;
        if (encoder_ != nullptr) {
            encoder_->Terminate();
            encoder_ = nullptr;
        }
        if (context_ != nullptr) {
            context_->Terminate();
            context_ = nullptr;
        }
        factory_ = nullptr;
        if (dll_ != nullptr) {
            FreeLibrary(dll_);
            dll_ = nullptr;
        }
        for (ComPtr<ID3D11Texture2D> &tex : textures_) {
            tex.Reset();
        }
        references_.clear();
        device_.Reset();
    }

    ComPtr<ID3D11Device> device_;
    HMODULE dll_ = nullptr;
    amf::AMFFactory *factory_ = nullptr;
    amf::AMFContextPtr context_;
    amf::AMFComponentPtr encoder_;
    amf::AMFSurfacePtr pending_surface_;
    std::array<ComPtr<ID3D11Texture2D>, kInputSlotCount> textures_{};
    bool own_textures_ = false;
    size_t next_slot_ = 0;

    pf_codec codec_ = PF_CODEC_HEVC;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t tex_width_ = 0;
    uint32_t tex_height_ = 0;
    uint32_t fps_num_ = 60;
    uint32_t fps_den_ = 1;
    uint32_t window_ = 1;
    bool invalidation_ = false;
    bool resync_ = false;
    uint64_t order_ = 0;
    uint32_t next_ltr_slot_ = 0;
    std::vector<Reference> references_;
};

} // namespace

uint32_t probe_amf_encoder_codecs(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height)
{
    if (device == nullptr || width == 0 || height == 0 || get_d3d11_device_vendor_id(device.Get()) != 0x1002) {
        return 0;
    }

    HMODULE dll = nullptr;
    amf::AMFFactory *factory = nullptr;
    bool unsupported = false;
    std::string error;
    if (!load_amf_factory(dll, factory, unsupported, error)) {
        return 0;
    }

    uint32_t mask = 0;
    {
        const uint32_t tex_w = (width + 1u) & ~1u;
        const uint32_t tex_h = (height + 1u) & ~1u;
        const AMFSize frame_size = AMFConstructSize(static_cast<amf_int32>(width), static_cast<amf_int32>(height));
        const AMFRate frame_rate = AMFConstructRate(60, 1);

        amf::AMFContextPtr context;
        if (factory->CreateContext(&context) == AMF_OK && context != nullptr
            && context->InitDX11(device.Get()) == AMF_OK) {
            struct Entry {
                const wchar_t *id;
                pf_codec codec;
                uint32_t bit;
            };
            const Entry entries[] = {
                {AMFVideoEncoderVCE_AVC, PF_CODEC_H264, net::kCodecBitH264},
                {AMFVideoEncoder_HEVC, PF_CODEC_HEVC, net::kCodecBitHevc},
                {AMFVideoEncoder_AV1, PF_CODEC_AV1, net::kCodecBitAv1},
            };
            for (const Entry &e : entries) {
                amf::AMFComponentPtr comp;
                if (factory->CreateComponent(context, e.id, &comp) == AMF_OK && comp != nullptr) {
                    std::string why;
                    if (check_component_hw_caps(comp, width, height, why)) {
                        if (e.codec == PF_CODEC_H264) {
                            comp->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
                            comp->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, frame_size);
                            comp->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, frame_rate);
                        } else if (e.codec == PF_CODEC_HEVC) {
                            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY));
                            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, frame_size);
                            comp->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, frame_rate);
                        } else {
                            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_USAGE,
                                              static_cast<amf_int64>(AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY));
                            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMESIZE, frame_size);
                            comp->SetProperty(AMF_VIDEO_ENCODER_AV1_FRAMERATE, frame_rate);
                        }
                        if (comp->Init(amf::AMF_SURFACE_NV12, static_cast<amf_int32>(tex_w),
                                       static_cast<amf_int32>(tex_h))
                            == AMF_OK) {
                            mask |= e.bit;
                        }
                    }
                    comp->Terminate();
                }
            }
            context->Terminate();
        }
    }

    FreeLibrary(dll);
    return mask;
}

std::unique_ptr<VideoEncoder> create_amf_encoder(ComPtr<ID3D11Device> device, const EncoderConfig &config,
                                                 bool &unsupported, std::string &error)
{
    auto encoder = std::make_unique<AmfEncoder>();
    if (!encoder->init(std::move(device), config, unsupported, error)) {
        return nullptr;
    }
    return encoder;
}

} // namespace pf::win
