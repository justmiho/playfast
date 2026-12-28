#include "vpl_decoder.h"

#include "../log.h"
#include "../net/control_protocol.h"

#include <vpl/mfx.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pf::win {

namespace {

std::string vpl_dec_status_string(const char *what, mfxStatus status)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s: mfxStatus %d", what, static_cast<int>(status));
    return buf;
}

void set_vpl_dec_filter_u32(mfxLoader loader, const char *name, mfxU32 value)
{
    mfxConfig cfg = MFXCreateConfig(loader);
    mfxVariant var{};
    var.Version.Version = MFX_VARIANT_VERSION;
    var.Type = MFX_VARIANT_TYPE_U32;
    var.Data.U32 = value;
    MFXSetConfigFilterProperty(cfg, reinterpret_cast<const mfxU8 *>(name), var);
}

mfxU16 align16_u16(uint32_t v)
{
    return static_cast<mfxU16>((v + 15u) & ~15u);
}

class VplDecoder final : public VideoDecoder {
public:
    ~VplDecoder() override { close(); }

    bool init(ComPtr<ID3D11Device> device, pf_codec codec, uint32_t reference_window, bool &unsupported,
              std::string &error)
    {
        unsupported = false;
        if (device == nullptr) {
            error = "D3D11 device is null";
            return false;
        }
        if (codec != PF_CODEC_HEVC) {
            unsupported = true;
            error = "Intel VPL hardware 4:4:4 decode is only supported for HEVC RExt";
            return false;
        }

        device_ = std::move(device);
        device_->GetImmediateContext(&context_);
        ComPtr<ID3D11Multithread> mt;
        if (context_ && SUCCEEDED(context_.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        codec_ = codec;
        reference_window_ = std::max<uint32_t>(reference_window, 1u);

        loader_ = MFXLoad();
        if (loader_ == nullptr) {
            unsupported = true;
            error = "MFXLoad failed";
            return false;
        }
        set_vpl_dec_filter_u32(loader_, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
        set_vpl_dec_filter_u32(loader_, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
        set_vpl_dec_filter_u32(loader_, "mfxImplDescription.VendorID", 0x8086);
        set_vpl_dec_filter_u32(loader_, "mfxImplDescription.ApiVersion.Version", (2u << 16) | 0u);

        mfxStatus st = MFXCreateSession(loader_, 0, &session_);
        if (st != MFX_ERR_NONE || session_ == nullptr) {
            unsupported = true;
            error = vpl_dec_status_string("MFXCreateSession(VPL decode)", st);
            close();
            return false;
        }

        st = MFXVideoCORE_SetHandle(session_, MFX_HANDLE_D3D11_DEVICE, device_.Get());
        if (st != MFX_ERR_NONE) {
            error = vpl_dec_status_string("MFXVideoCORE_SetHandle(D3D11)", st);
            close();
            return false;
        }

        return true;
    }

    bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                std::string &error) override
    {
        got_frame = false;
        if (session_ == nullptr) {
            error = "VPL decoder session is null";
            return false;
        }
        if (data == nullptr || size == 0) {
            return true;
        }

        if (bs_buf_.size() < size + 64) {
            bs_buf_.resize(size + 4096);
        }
        std::memcpy(bs_buf_.data(), data, size);

        mfxBitstream bs{};
        bs.Data = bs_buf_.data();
        bs.DataOffset = 0;
        bs.DataLength = static_cast<mfxU32>(size);
        bs.MaxLength = static_cast<mfxU32>(bs_buf_.size());
        bs.DataFlag = MFX_BITSTREAM_COMPLETE_FRAME;
        bs.TimeStamp = static_cast<mfxU64>(tag);

        const auto init_from_header = [&]() -> mfxStatus {
            mfxVideoParam par{};
            par.mfx.CodecId = MFX_CODEC_HEVC;
            mfxStatus hst = MFXVideoDECODE_DecodeHeader(session_, &bs, &par);
            if (hst == MFX_ERR_MORE_DATA) {
                return hst;
            }
            if (hst < MFX_ERR_NONE) {
                error = vpl_dec_status_string("MFXVideoDECODE_DecodeHeader", hst);
                return hst;
            }
            par.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
            par.AsyncDepth = 1;
            par.mfx.FrameInfo.FourCC = MFX_FOURCC_AYUV;
            par.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV444;

            hst = MFXVideoDECODE_Init(session_, &par);
            if (hst < MFX_ERR_NONE) {
                error = vpl_dec_status_string("MFXVideoDECODE_Init(HEVC 4:4:4 AYUV)", hst);
                return hst;
            }
            initialized_ = true;
            width_ = par.mfx.FrameInfo.CropW != 0 ? par.mfx.FrameInfo.CropW : par.mfx.FrameInfo.Width;
            height_ = par.mfx.FrameInfo.CropH != 0 ? par.mfx.FrameInfo.CropH : par.mfx.FrameInfo.Height;
            log(PF_LOG_INFO, "decoder: Intel VPL HEVC RExt 4:4:4 (AYUV), %ux%u", width_, height_);
            return MFX_ERR_NONE;
        };

        if (!initialized_) {
            const mfxStatus hst = init_from_header();
            if (hst == MFX_ERR_MORE_DATA) {
                return true;
            }
            if (hst < MFX_ERR_NONE) {
                return false;
            }
        }

        mfxFrameSurface1 *out_surf = nullptr;
        mfxSyncPoint syncp = nullptr;
        mfxStatus st = MFX_ERR_NONE;
        for (int reinit_pass = 0; reinit_pass < 2; ++reinit_pass) {
            out_surf = nullptr;
            syncp = nullptr;
            for (int attempt = 0; attempt < 500; ++attempt) {
                st = MFXVideoDECODE_DecodeFrameAsync(session_, &bs, nullptr, &out_surf, &syncp);
                if (st != MFX_WRN_DEVICE_BUSY) {
                    break;
                }
                Sleep(1);
            }
            if (reinit_pass == 0
                && (st == MFX_ERR_INCOMPATIBLE_VIDEO_PARAM || st == MFX_WRN_INCOMPATIBLE_VIDEO_PARAM)) {
                release_held_surface();
                for (ComPtr<ID3D11Texture2D> &t : srv_ring_) {
                    t.Reset();
                }
                MFXVideoDECODE_Close(session_);
                initialized_ = false;
                bs.DataOffset = 0;
                bs.DataLength = static_cast<mfxU32>(size);
                const mfxStatus hst = init_from_header();
                if (hst == MFX_ERR_MORE_DATA) {
                    return true;
                }
                if (hst < MFX_ERR_NONE) {
                    return false;
                }
                continue;
            }
            break;
        }
        if (st == MFX_ERR_MORE_DATA || st == MFX_ERR_MORE_SURFACE) {
            return true;
        }
        if (st < MFX_ERR_NONE || out_surf == nullptr) {
            if (out_surf != nullptr && out_surf->FrameInterface != nullptr && out_surf->FrameInterface->Release != nullptr) {
                out_surf->FrameInterface->Release(out_surf);
            }
            error = vpl_dec_status_string("MFXVideoDECODE_DecodeFrameAsync", st);
            return false;
        }

        if (out_surf->FrameInterface != nullptr && out_surf->FrameInterface->Synchronize != nullptr) {
            st = out_surf->FrameInterface->Synchronize(out_surf, 5000);
        } else if (syncp != nullptr) {
            st = MFXVideoCORE_SyncOperation(session_, syncp, 5000);
        }
        if (st != MFX_ERR_NONE) {
            if (out_surf->FrameInterface != nullptr && out_surf->FrameInterface->Release != nullptr) {
                out_surf->FrameInterface->Release(out_surf);
            }
            error = vpl_dec_status_string("VPL decode Synchronize", st);
            return false;
        }

        mfxHDL native_hdl = nullptr;
        mfxResourceType res_type = static_cast<mfxResourceType>(0);
        st = out_surf->FrameInterface->GetNativeHandle(out_surf, &native_hdl, &res_type);
        if (st != MFX_ERR_NONE || res_type != MFX_RESOURCE_DX11_TEXTURE || native_hdl == nullptr) {
            out_surf->FrameInterface->Release(out_surf);
            error = vpl_dec_status_string("VPL decode GetNativeHandle", st);
            return false;
        }

        auto *src_tex = static_cast<ID3D11Texture2D *>(native_hdl);
        D3D11_TEXTURE2D_DESC src_desc{};
        src_tex->GetDesc(&src_desc);

        const uint32_t crop_w = out_surf->Info.CropW != 0 ? out_surf->Info.CropW : width_;
        const uint32_t crop_h = out_surf->Info.CropH != 0 ? out_surf->Info.CropH : height_;

        if ((src_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 && src_desc.ArraySize == 1) {
            release_held_surface();
            held_surface_ = out_surf;
            frame = {};
            frame.texture = src_tex;
            frame.array_index = 0;
            frame.width = crop_w;
            frame.height = crop_h;
            frame.tag = static_cast<int64_t>(out_surf->Data.TimeStamp);
            frame.format = PF_FRAME_FORMAT_D3D11_AYUV;
            got_frame = true;
            return true;
        }

        // 若 VPL 内部表面未带 D3D11_BIND_SHADER_RESOURCE，在 GPU 显存内做一次零 CPU 拷贝到带 SRV 的双缓冲 AYUV 纹理。
        ComPtr<ID3D11Texture2D> &dst_tex = srv_ring_[next_slot_++ % srv_ring_.size()];
        D3D11_TEXTURE2D_DESC existing{};
        if (dst_tex) {
            dst_tex->GetDesc(&existing);
        }
        if (!dst_tex || existing.Width != src_desc.Width || existing.Height != src_desc.Height) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = src_desc.Width;
            td.Height = src_desc.Height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_AYUV;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            dst_tex.Reset();
            const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &dst_tex);
            if (FAILED(hr)) {
                out_surf->FrameInterface->Release(out_surf);
                error = "CreateTexture2D(VPL AYUV SRV) failed: " + hresult_string(hr);
                return false;
            }
        }
        context_->CopySubresourceRegion(dst_tex.Get(), 0, 0, 0, 0, src_tex, 0, nullptr);
        const int64_t out_tag = static_cast<int64_t>(out_surf->Data.TimeStamp);
        out_surf->FrameInterface->Release(out_surf);

        frame = {};
        frame.texture = dst_tex.Get();
        frame.array_index = 0;
        frame.width = crop_w;
        frame.height = crop_h;
        frame.tag = out_tag;
        frame.format = PF_FRAME_FORMAT_D3D11_AYUV;
        got_frame = true;
        return true;
    }

    uint32_t reference_window() const override { return reference_window_; }
    pf_codec codec() const override { return codec_; }
    bool chroma_444() const override { return true; }
    const char *name() const override { return "Intel VPL Decode"; }

private:
    void release_held_surface()
    {
        if (held_surface_ != nullptr) {
            if (held_surface_->FrameInterface != nullptr && held_surface_->FrameInterface->Release != nullptr) {
                held_surface_->FrameInterface->Release(held_surface_);
            }
            held_surface_ = nullptr;
        }
    }

    void close()
    {
        release_held_surface();
        if (initialized_ && session_ != nullptr) {
            MFXVideoDECODE_Close(session_);
            initialized_ = false;
        }
        if (session_ != nullptr) {
            MFXClose(session_);
            session_ = nullptr;
        }
        if (loader_ != nullptr) {
            MFXUnload(loader_);
            loader_ = nullptr;
        }
        for (ComPtr<ID3D11Texture2D> &t : srv_ring_) {
            t.Reset();
        }
        context_.Reset();
        device_.Reset();
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    pf_codec codec_ = PF_CODEC_HEVC;
    uint32_t reference_window_ = 1;
    uint32_t width_ = 0;
    uint32_t height_ = 0;

    mfxLoader loader_ = nullptr;
    mfxSession session_ = nullptr;
    bool initialized_ = false;
    mfxFrameSurface1 *held_surface_ = nullptr;
    std::array<ComPtr<ID3D11Texture2D>, 2> srv_ring_{};
    size_t next_slot_ = 0;
    std::vector<uint8_t> bs_buf_;
};

} // namespace

uint32_t probe_vpl_decoder_444_codecs(ComPtr<ID3D11Device> device)
{
    if (!device) {
        return 0;
    }
    mfxLoader loader = MFXLoad();
    if (loader == nullptr) {
        return 0;
    }
    set_vpl_dec_filter_u32(loader, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
    set_vpl_dec_filter_u32(loader, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
    set_vpl_dec_filter_u32(loader, "mfxImplDescription.VendorID", 0x8086);
    set_vpl_dec_filter_u32(loader, "mfxImplDescription.ApiVersion.Version", (2u << 16) | 0u);

    mfxSession session = nullptr;
    if (MFXCreateSession(loader, 0, &session) != MFX_ERR_NONE || session == nullptr) {
        MFXUnload(loader);
        return 0;
    }

    uint32_t mask = 0;
    if (MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device.Get()) == MFX_ERR_NONE) {
        mfxVideoParam in{};
        in.AsyncDepth = 1;
        in.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
        in.mfx.CodecId = MFX_CODEC_HEVC;
        in.mfx.CodecProfile = MFX_PROFILE_HEVC_REXT;
        in.mfx.CodecLevel = MFX_LEVEL_HEVC_51;
        in.mfx.FrameInfo.FourCC = MFX_FOURCC_AYUV;
        in.mfx.FrameInfo.ChromaFormat = MFX_CHROMAFORMAT_YUV444;
        in.mfx.FrameInfo.BitDepthLuma = 8;
        in.mfx.FrameInfo.BitDepthChroma = 8;
        in.mfx.FrameInfo.Width = align16_u16(1920);
        in.mfx.FrameInfo.Height = align16_u16(1080);
        in.mfx.FrameInfo.CropW = 1920;
        in.mfx.FrameInfo.CropH = 1080;
        in.mfx.FrameInfo.FrameRateExtN = 60;
        in.mfx.FrameInfo.FrameRateExtD = 1;
        in.mfx.FrameInfo.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;

        mfxVideoParam out = in;
        if (MFXVideoDECODE_Query(session, &in, &out) >= MFX_ERR_NONE) {
            mask |= net::kCodecBitHevc_444;
        }
    }

    MFXClose(session);
    MFXUnload(loader);
    return mask;
}

std::unique_ptr<VideoDecoder> create_vpl_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                 uint32_t reference_window, bool &unsupported, std::string &error)
{
    auto decoder = std::make_unique<VplDecoder>();
    if (!decoder->init(std::move(device), codec, reference_window, unsupported, error)) {
        return nullptr;
    }
    return decoder;
}

} // namespace pf::win
