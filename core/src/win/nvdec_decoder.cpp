#include "nvdec_decoder.h"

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

namespace pf::win {

namespace {

std::string cu_error_string(CudaFunctions *cu, const char *what, CUresult cr)
{
    const char *name = nullptr;
    if (cu != nullptr && cu->cuGetErrorName != nullptr) {
        cu->cuGetErrorName(cr, &name);
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s: CUDA %s (%d)", what, name != nullptr ? name : "ERR", static_cast<int>(cr));
    return buf;
}

bool query_d3d11_adapter(ID3D11Device *device, ComPtr<IDXGIAdapter> &out_adapter)
{
    out_adapter.Reset();
    if (device == nullptr) {
        return false;
    }
    ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) {
        return false;
    }
    return SUCCEEDED(dxgi_dev->GetAdapter(&out_adapter)) && out_adapter != nullptr;
}

// 同步 cuStreamSynchronize 拷贝模式下仅需双缓冲（1 槽渲染持有 + 1 槽写入），相比 4 槽省一半输出显存。
constexpr size_t kOutputRingSize = 2;

class NvdecDecoder final : public VideoDecoder {
public:
    ~NvdecDecoder() override { close(); }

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
            error = std::string("NVDEC hardware 4:4:4 decode is only supported for HEVC (got ")
                + net::codec_name(codec) + ")";
            return false;
        }

        device_ = std::move(device);
        codec_ = codec;
        reference_window_ = std::max<uint32_t>(reference_window, 1u);

        ComPtr<ID3D11DeviceContext> d3d_ctx;
        device_->GetImmediateContext(&d3d_ctx);
        ComPtr<ID3D11Multithread> mt;
        if (d3d_ctx && SUCCEEDED(d3d_ctx.As(&mt))) {
            mt->SetMultithreadProtected(TRUE);
        }

        ComPtr<IDXGIAdapter> adapter;
        if (!query_d3d11_adapter(device_.Get(), adapter)) {
            error = "failed to query IDXGIAdapter from D3D11 device";
            return false;
        }

        if (cuda_load_functions(&cu_, nullptr) != 0 || cu_ == nullptr) {
            unsupported = true;
            error = "nvcuda.dll not found in System32";
            close();
            return false;
        }
        if (cuvid_load_functions(&cv_, nullptr) != 0 || cv_ == nullptr) {
            unsupported = true;
            error = "nvcuvid.dll not found in System32";
            close();
            return false;
        }

        CUresult cr = cu_->cuInit(0);
        if (cr != CUDA_SUCCESS) {
            unsupported = true;
            error = cu_error_string(cu_, "cuInit", cr);
            close();
            return false;
        }

        CUdevice cudev = 0;
        cr = cu_->cuD3D11GetDevice(&cudev, adapter.Get());
        if (cr != CUDA_SUCCESS) {
            unsupported = true;
            error = cu_error_string(cu_, "cuD3D11GetDevice", cr);
            close();
            return false;
        }

        cr = cu_->cuCtxCreate(&cuctx_, 0, cudev);
        if (cr != CUDA_SUCCESS || cuctx_ == nullptr) {
            error = cu_error_string(cu_, "cuCtxCreate", cr);
            close();
            return false;
        }

        CUVIDDECODECAPS caps{};
        caps.eCodecType = cudaVideoCodec_HEVC;
        caps.eChromaFormat = cudaVideoChromaFormat_444;
        caps.nBitDepthMinus8 = 0;
        cr = cv_->cuvidGetDecoderCaps(&caps);
        if (cr != CUDA_SUCCESS || caps.bIsSupported == 0
            || (caps.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_YUV444)) == 0) {
            CUcontext popped = nullptr;
            cu_->cuCtxPopCurrent(&popped);
            unsupported = true;
            error = "NVDEC hardware on this GPU does not support HEVC 4:4:4 8-bit";
            close();
            return false;
        }

        cr = cu_->cuStreamCreate(&stream_, CU_STREAM_NON_BLOCKING);
        if (cr != CUDA_SUCCESS) {
            CUcontext popped = nullptr;
            cu_->cuCtxPopCurrent(&popped);
            error = cu_error_string(cu_, "cuStreamCreate", cr);
            close();
            return false;
        }

        num_decode_surfaces_ = std::clamp<uint32_t>(reference_window_ + 6u, 12u, 24u);

        CUVIDPARSERPARAMS pparams{};
        pparams.CodecType = cudaVideoCodec_HEVC;
        pparams.ulMaxNumDecodeSurfaces = num_decode_surfaces_;
        pparams.ulClockRate = 10000000;
        pparams.ulErrorThreshold = 100; // 参考帧失效后允许缺失的未引用 RPS 条目继续硬解
        pparams.ulMaxDisplayDelay = 0;  // 零重排延迟：解完当帧立刻回调输出
        pparams.pUserData = this;
        pparams.pfnSequenceCallback = &NvdecDecoder::on_sequence_cb;
        pparams.pfnDecodePicture = &NvdecDecoder::on_decode_cb;
        pparams.pfnDisplayPicture = &NvdecDecoder::on_display_cb;

        cr = cv_->cuvidCreateVideoParser(&parser_, &pparams);
        CUcontext popped = nullptr;
        cu_->cuCtxPopCurrent(&popped);
        if (cr != CUDA_SUCCESS || parser_ == nullptr) {
            error = cu_error_string(cu_, "cuvidCreateVideoParser", cr);
            close();
            return false;
        }
        return true;
    }

    bool decode(const uint8_t *data, size_t size, int64_t tag, DecodedFrame &frame, bool &got_frame,
                std::string &error) override
    {
        got_frame = false;
        if (parser_ == nullptr || cuctx_ == nullptr) {
            error = "NVDEC decoder is not initialized";
            return false;
        }
        if (data == nullptr || size == 0) {
            return true;
        }

        CUresult cr = cu_->cuCtxPushCurrent(cuctx_);
        if (cr != CUDA_SUCCESS) {
            error = cu_error_string(cu_, "cuCtxPushCurrent", cr);
            return false;
        }

        cb_error_.clear();
        has_output_ = false;

        CUVIDSOURCEDATAPACKET pkt{};
        pkt.flags = CUVID_PKT_TIMESTAMP | CUVID_PKT_ENDOFPICTURE;
        pkt.payload_size = static_cast<tcu_ulong>(size);
        pkt.payload = data;
        pkt.timestamp = static_cast<CUvideotimestamp>(tag);

        cr = cv_->cuvidParseVideoData(parser_, &pkt);

        CUcontext popped = nullptr;
        cu_->cuCtxPopCurrent(&popped);

        if (cr != CUDA_SUCCESS || !cb_error_.empty()) {
            error = !cb_error_.empty() ? cb_error_ : cu_error_string(cu_, "cuvidParseVideoData", cr);
            return false;
        }
        if (has_output_) {
            frame = latest_frame_;
            got_frame = true;
        }
        return true;
    }

    uint32_t reference_window() const override { return reference_window_; }
    pf_codec codec() const override { return codec_; }
    bool chroma_444() const override { return true; }
    const char *name() const override { return "NVIDIA NVDEC"; }

private:
    struct OutputSlot {
        ComPtr<ID3D11Texture2D> texture;
        CUgraphicsResource cuda_res = nullptr;
    };

    static int CUDAAPI on_sequence_cb(void *user, CUVIDEOFORMAT *fmt)
    {
        return static_cast<NvdecDecoder *>(user)->handle_sequence(fmt);
    }

    static int CUDAAPI on_decode_cb(void *user, CUVIDPICPARAMS *pic)
    {
        return static_cast<NvdecDecoder *>(user)->handle_decode(pic);
    }

    static int CUDAAPI on_display_cb(void *user, CUVIDPARSERDISPINFO *disp)
    {
        return static_cast<NvdecDecoder *>(user)->handle_display(disp);
    }

    int handle_sequence(CUVIDEOFORMAT *fmt)
    {
        if (fmt == nullptr) {
            cb_error_ = "NVDEC received null CUVIDEOFORMAT";
            return 0;
        }
        if (fmt->codec != cudaVideoCodec_HEVC || fmt->chroma_format != cudaVideoChromaFormat_444
            || fmt->bit_depth_luma_minus8 != 0) {
            cb_error_ = "NVDEC received unexpected bitstream format (expected HEVC 4:4:4 8-bit)";
            return 0;
        }

        const int disp_w_i = fmt->display_area.right - fmt->display_area.left;
        const int disp_h_i = fmt->display_area.bottom - fmt->display_area.top;
        const uint32_t disp_w = disp_w_i > 0 ? static_cast<uint32_t>(disp_w_i) : fmt->coded_width;
        const uint32_t disp_h = disp_h_i > 0 ? static_cast<uint32_t>(disp_h_i) : fmt->coded_height;
        const uint32_t target_w = (disp_w + 1u) & ~1u;
        const uint32_t target_h = (disp_h + 1u) & ~1u;
        const uint32_t surfaces =
            std::max<uint32_t>(num_decode_surfaces_, static_cast<uint32_t>(fmt->min_num_decode_surfaces) + 4u);

        if (decoder_ != nullptr && fmt->coded_width == coded_width_ && fmt->coded_height == coded_height_
            && disp_w == display_width_ && disp_h == display_height_ && surfaces <= num_decode_surfaces_) {
            return static_cast<int>(num_decode_surfaces_);
        }

        if (decoder_ != nullptr) {
            cv_->cuvidDestroyDecoder(decoder_);
            decoder_ = nullptr;
        }

        CUVIDDECODECREATEINFO info{};
        info.ulWidth = fmt->coded_width;
        info.ulHeight = fmt->coded_height;
        info.ulNumDecodeSurfaces = surfaces;
        info.CodecType = cudaVideoCodec_HEVC;
        info.ChromaFormat = cudaVideoChromaFormat_444;
        info.ulCreationFlags = cudaVideoCreate_PreferCUVID;
        info.bitDepthMinus8 = 0;
        info.ulIntraDecodeOnly = 0;
        // 按当前码流实际编码尺寸分配 DPB 表面池（分辨率变化时由 handle_sequence 重建解码器），
        // 避免按 8192x8192 硬件上限预留导致单路解码多占数 GB 显存。
        info.ulMaxWidth = fmt->coded_width;
        info.ulMaxHeight = fmt->coded_height;
        info.display_area.left = static_cast<short>(fmt->display_area.left);
        info.display_area.top = static_cast<short>(fmt->display_area.top);
        info.display_area.right = static_cast<short>(fmt->display_area.left + static_cast<int>(disp_w));
        info.display_area.bottom = static_cast<short>(fmt->display_area.top + static_cast<int>(disp_h));
        info.OutputFormat = cudaVideoSurfaceFormat_YUV444;
        info.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
        info.ulTargetWidth = target_w;
        info.ulTargetHeight = target_h;
        info.ulNumOutputSurfaces = 2;
        info.target_rect.left = 0;
        info.target_rect.top = 0;
        info.target_rect.right = static_cast<short>(target_w);
        info.target_rect.bottom = static_cast<short>(target_h);

        const CUresult cr = cv_->cuvidCreateDecoder(&decoder_, &info);
        if (cr != CUDA_SUCCESS || decoder_ == nullptr) {
            cb_error_ = cu_error_string(cu_, "cuvidCreateDecoder", cr);
            return 0;
        }

        if (!allocate_output_ring(target_w, target_h)) {
            return 0;
        }

        coded_width_ = fmt->coded_width;
        coded_height_ = fmt->coded_height;
        display_width_ = disp_w;
        display_height_ = disp_h;
        target_width_ = target_w;
        target_height_ = target_h;
        num_decode_surfaces_ = surfaces;

        log(PF_LOG_INFO,
            "decoder: NVIDIA NVDEC HEVC 4:4:4, %ux%u (coded %ux%u), pool of %u surfaces -> D3D11 R8x3 Texture2DArray",
            display_width_, display_height_, coded_width_, coded_height_, num_decode_surfaces_);
        return static_cast<int>(num_decode_surfaces_);
    }

    bool allocate_output_ring(uint32_t tex_w, uint32_t tex_h)
    {
        release_output_ring();
        for (OutputSlot &slot : slots_) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = tex_w;
            td.Height = tex_h;
            td.MipLevels = 1;
            td.ArraySize = 3; // Slice 0 = Y, Slice 1 = U, Slice 2 = V
            td.Format = DXGI_FORMAT_R8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const HRESULT hr = device_->CreateTexture2D(&td, nullptr, &slot.texture);
            if (FAILED(hr)) {
                cb_error_ = "CreateTexture2D(NVDEC YUV444 R8x3) failed: " + hresult_string(hr);
                release_output_ring();
                return false;
            }
            const CUresult cr = cu_->cuGraphicsD3D11RegisterResource(&slot.cuda_res, slot.texture.Get(),
                                                                     CU_GRAPHICS_REGISTER_FLAGS_SURFACE_LDST);
            if (cr != CUDA_SUCCESS) {
                // 部分驱动对 R8_UNORM SRV 纹理要求 FLAGS_NONE，自动回退一次。
                const CUresult cr2 = cu_->cuGraphicsD3D11RegisterResource(&slot.cuda_res, slot.texture.Get(),
                                                                          CU_GRAPHICS_REGISTER_FLAGS_NONE);
                if (cr2 != CUDA_SUCCESS) {
                    cb_error_ = cu_error_string(cu_, "cuGraphicsD3D11RegisterResource", cr2);
                    release_output_ring();
                    return false;
                }
            }
        }
        return true;
    }

    void release_output_ring()
    {
        for (OutputSlot &slot : slots_) {
            if (slot.cuda_res != nullptr && cu_ != nullptr && cu_->cuGraphicsUnregisterResource != nullptr) {
                cu_->cuGraphicsUnregisterResource(slot.cuda_res);
                slot.cuda_res = nullptr;
            }
            slot.texture.Reset();
        }
    }

    int handle_decode(CUVIDPICPARAMS *pic)
    {
        if (decoder_ == nullptr || pic == nullptr) {
            cb_error_ = "NVDEC handle_decode called before sequence header";
            return 0;
        }
        const CUresult cr = cv_->cuvidDecodePicture(decoder_, pic);
        if (cr != CUDA_SUCCESS) {
            cb_error_ = cu_error_string(cu_, "cuvidDecodePicture", cr);
            return 0;
        }
        return 1;
    }

    int handle_display(CUVIDPARSERDISPINFO *disp)
    {
        if (disp == nullptr || decoder_ == nullptr) {
            return 1;
        }

        CUVIDPROCPARAMS vpp{};
        vpp.progressive_frame = 1;
        vpp.output_stream = stream_;

        CUdeviceptr mapped_ptr = 0;
        unsigned int pitch = 0;
        CUresult cr = cv_->cuvidMapVideoFrame(decoder_, disp->picture_index, &mapped_ptr, &pitch, &vpp);
        if (cr != CUDA_SUCCESS) {
            cb_error_ = cu_error_string(cu_, "cuvidMapVideoFrame", cr);
            return 0;
        }

        OutputSlot &slot = slots_[next_slot_ % slots_.size()];
        ++next_slot_;

        cr = cu_->cuGraphicsMapResources(1, &slot.cuda_res, stream_);
        if (cr != CUDA_SUCCESS) {
            cv_->cuvidUnmapVideoFrame(decoder_, mapped_ptr);
            cb_error_ = cu_error_string(cu_, "cuGraphicsMapResources", cr);
            return 0;
        }

        bool copy_ok = true;
        for (unsigned int plane = 0; plane < 3; ++plane) {
            CUarray dst_arr = nullptr;
            cr = cu_->cuGraphicsSubResourceGetMappedArray(&dst_arr, slot.cuda_res, plane, 0);
            if (cr != CUDA_SUCCESS || dst_arr == nullptr) {
                cb_error_ = cu_error_string(cu_, "cuGraphicsSubResourceGetMappedArray", cr);
                copy_ok = false;
                break;
            }

            CUDA_MEMCPY2D cpy{};
            cpy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
            cpy.srcDevice = mapped_ptr;
            cpy.srcPitch = pitch;
            cpy.srcY = static_cast<size_t>(plane) * target_height_;
            cpy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
            cpy.dstArray = dst_arr;
            cpy.WidthInBytes = display_width_;
            cpy.Height = display_height_;
            cr = cu_->cuMemcpy2DAsync(&cpy, stream_);
            if (cr != CUDA_SUCCESS) {
                cb_error_ = cu_error_string(cu_, "cuMemcpy2DAsync(NVDEC->D3D11)", cr);
                copy_ok = false;
                break;
            }
        }

        cu_->cuGraphicsUnmapResources(1, &slot.cuda_res, stream_);
        cv_->cuvidUnmapVideoFrame(decoder_, mapped_ptr);
        if (!copy_ok) {
            return 0;
        }

        cr = cu_->cuStreamSynchronize(stream_);
        if (cr != CUDA_SUCCESS) {
            cb_error_ = cu_error_string(cu_, "cuStreamSynchronize", cr);
            return 0;
        }

        latest_frame_ = {};
        latest_frame_.texture = slot.texture.Get();
        latest_frame_.array_index = 0;
        latest_frame_.width = display_width_;
        latest_frame_.height = display_height_;
        latest_frame_.tag = static_cast<int64_t>(disp->timestamp);
        latest_frame_.format = PF_FRAME_FORMAT_D3D11_YUV444;
        has_output_ = true;
        return 1;
    }

    void close()
    {
        if (cuctx_ != nullptr && cu_ != nullptr) {
            cu_->cuCtxPushCurrent(cuctx_);
            release_output_ring();
            if (parser_ != nullptr && cv_ != nullptr && cv_->cuvidDestroyVideoParser != nullptr) {
                cv_->cuvidDestroyVideoParser(parser_);
                parser_ = nullptr;
            }
            if (decoder_ != nullptr && cv_ != nullptr && cv_->cuvidDestroyDecoder != nullptr) {
                cv_->cuvidDestroyDecoder(decoder_);
                decoder_ = nullptr;
            }
            if (stream_ != nullptr && cu_->cuStreamDestroy != nullptr) {
                cu_->cuStreamDestroy(stream_);
                stream_ = nullptr;
            }
            CUcontext popped = nullptr;
            cu_->cuCtxPopCurrent(&popped);
            if (cu_->cuCtxDestroy != nullptr) {
                cu_->cuCtxDestroy(cuctx_);
            }
            cuctx_ = nullptr;
        } else {
            for (OutputSlot &slot : slots_) {
                slot.cuda_res = nullptr;
                slot.texture.Reset();
            }
        }
        if (cv_ != nullptr) {
            cuvid_free_functions(&cv_);
        }
        if (cu_ != nullptr) {
            cuda_free_functions(&cu_);
        }
        device_.Reset();
    }

    ComPtr<ID3D11Device> device_;
    pf_codec codec_ = PF_CODEC_HEVC;
    uint32_t reference_window_ = 1;
    uint32_t num_decode_surfaces_ = 20;

    CudaFunctions *cu_ = nullptr;
    CuvidFunctions *cv_ = nullptr;
    CUcontext cuctx_ = nullptr;
    CUstream stream_ = nullptr;
    CUvideoparser parser_ = nullptr;
    CUvideodecoder decoder_ = nullptr;

    uint32_t coded_width_ = 0;
    uint32_t coded_height_ = 0;
    uint32_t display_width_ = 0;
    uint32_t display_height_ = 0;
    uint32_t target_width_ = 0;
    uint32_t target_height_ = 0;

    std::array<OutputSlot, kOutputRingSize> slots_{};
    size_t next_slot_ = 0;
    DecodedFrame latest_frame_{};
    bool has_output_ = false;
    std::string cb_error_;
};

} // namespace

uint32_t probe_nvdec_decoder_444_codecs(ComPtr<ID3D11Device> device)
{
    ComPtr<IDXGIAdapter> adapter;
    if (!query_d3d11_adapter(device.Get(), adapter)) {
        return 0;
    }

    CudaFunctions *cu = nullptr;
    CuvidFunctions *cv = nullptr;
    if (cuda_load_functions(&cu, nullptr) != 0 || cu == nullptr) {
        return 0;
    }
    if (cuvid_load_functions(&cv, nullptr) != 0 || cv == nullptr) {
        cuda_free_functions(&cu);
        return 0;
    }

    uint32_t mask = 0;
    CUdevice cudev = 0;
    CUcontext cuctx = nullptr;
    if (cu->cuInit(0) == CUDA_SUCCESS && cu->cuD3D11GetDevice(&cudev, adapter.Get()) == CUDA_SUCCESS
        && cu->cuCtxCreate(&cuctx, 0, cudev) == CUDA_SUCCESS && cuctx != nullptr) {
        CUVIDDECODECAPS caps{};
        caps.eCodecType = cudaVideoCodec_HEVC;
        caps.eChromaFormat = cudaVideoChromaFormat_444;
        caps.nBitDepthMinus8 = 0;
        const bool caps_ok = (cv->cuvidGetDecoderCaps(&caps) == CUDA_SUCCESS && caps.bIsSupported != 0
                              && (caps.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_YUV444)) != 0);

        bool interop_ok = false;
        if (caps_ok) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 64;
            td.Height = 64;
            td.MipLevels = 1;
            td.ArraySize = 3;
            td.Format = DXGI_FORMAT_R8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> probe_tex;
            if (SUCCEEDED(device->CreateTexture2D(&td, nullptr, &probe_tex))) {
                CUgraphicsResource res = nullptr;
                if (cu->cuGraphicsD3D11RegisterResource(&res, probe_tex.Get(), CU_GRAPHICS_REGISTER_FLAGS_NONE)
                    == CUDA_SUCCESS) {
                    interop_ok = true;
                    cu->cuGraphicsUnregisterResource(res);
                }
            }
        }
        if (caps_ok && interop_ok) {
            mask |= net::kCodecBitHevc_444;
        }
        cu->cuCtxDestroy(cuctx);
    }

    cuvid_free_functions(&cv);
    cuda_free_functions(&cu);
    return mask;
}

std::unique_ptr<VideoDecoder> create_nvdec_decoder(ComPtr<ID3D11Device> device, pf_codec codec,
                                                   uint32_t reference_window, bool &unsupported, std::string &error)
{
    auto decoder = std::make_unique<NvdecDecoder>();
    if (!decoder->init(std::move(device), codec, reference_window, unsupported, error)) {
        return nullptr;
    }
    return decoder;
}

} // namespace pf::win
