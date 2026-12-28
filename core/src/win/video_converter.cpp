#include "video_converter.h"

#include "../log.h"

#include "bgra_to_ayuv_ps.h"
#include "bgra_to_ayuv_vs.h"

namespace pf::win {

std::unique_ptr<VideoConverter> VideoConverter::create(ComPtr<ID3D11Device> device, uint32_t src_width,
                                                       uint32_t src_height, uint32_t dst_width, uint32_t dst_height,
                                                       uint32_t fps_num, uint32_t fps_den, std::string &error,
                                                       DXGI_FORMAT target_format)
{
    if (device == nullptr || src_width == 0 || src_height == 0 || dst_width == 0 || dst_height == 0) {
        error = "invalid VideoConverter device or dimensions";
        return nullptr;
    }

    std::unique_ptr<VideoConverter> self(new VideoConverter());
    self->device_ = std::move(device);
    self->device_->GetImmediateContext(&self->context_);
    self->target_format_ = target_format;
    self->src_width_ = src_width;
    self->src_height_ = src_height;
    self->dst_width_ = dst_width;
    self->dst_height_ = dst_height;

    if (target_format == DXGI_FORMAT_NV12) {
        if (!self->init_nv12_processor(fps_num, fps_den, error)) {
            return nullptr;
        }
        return self;
    }
    if (target_format == DXGI_FORMAT_AYUV) {
        if (!self->init_ayuv_shader(error)) {
            return nullptr;
        }
        return self;
    }

    error = "unsupported VideoConverter target DXGI_FORMAT";
    return nullptr;
}

bool VideoConverter::init_nv12_processor(uint32_t fps_num, uint32_t fps_den, std::string &error)
{
    HRESULT hr = device_.As(&video_device_);
    if (SUCCEEDED(hr)) {
        hr = context_.As(&video_context_);
    }
    if (FAILED(hr)) {
        error = "D3D11 device has no video support: " + hresult_string(hr);
        return false;
    }

    const bool scaling = (src_width_ != dst_width_ || src_height_ != dst_height_);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = {fps_num, fps_den};
    content.InputWidth = src_width_;
    content.InputHeight = src_height_;
    content.OutputFrameRate = {fps_num, fps_den};
    content.OutputWidth = dst_width_;
    content.OutputHeight = dst_height_;
    content.Usage = scaling ? D3D11_VIDEO_USAGE_OPTIMAL_QUALITY : D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    hr = video_device_->CreateVideoProcessorEnumerator(&content, &enumerator_);
    if (FAILED(hr) && scaling) {
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        hr = video_device_->CreateVideoProcessorEnumerator(&content, &enumerator_);
        if (FAILED(hr)) {
            content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
            hr = video_device_->CreateVideoProcessorEnumerator(&content, &enumerator_);
        }
    }
    if (FAILED(hr)) {
        error = "CreateVideoProcessorEnumerator failed: " + hresult_string(hr);
        return false;
    }

    UINT flags = 0;
    if (FAILED(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &flags))
        || (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0) {
        error = "video processor does not accept BGRA input";
        return false;
    }
    flags = 0;
    if (FAILED(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &flags))
        || (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0) {
        error = "video processor cannot output NV12";
        return false;
    }

    hr = video_device_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) {
        error = "CreateVideoProcessor failed: " + hresult_string(hr);
        return false;
    }

    ID3D11VideoContext *vc = video_context_.Get();
    ID3D11VideoProcessor *vp = processor_.Get();

    // 只要颜色转换，不要驱动自作主张的"画质增强"（降噪、锐化之类）。
    vc->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
    vc->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vc->VideoProcessorSetStreamOutputRate(vp, 0, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);

    const RECT src_rect = {0, 0, static_cast<LONG>(src_width_), static_cast<LONG>(src_height_)};
    const RECT dst_rect = {0, 0, static_cast<LONG>(dst_width_), static_cast<LONG>(dst_height_)};
    vc->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src_rect);
    vc->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst_rect);
    vc->VideoProcessorSetOutputTargetRect(vp, TRUE, &dst_rect);

    // 桌面是 sRGB full range；输出 BT.709 limited range。
    ComPtr<ID3D11VideoContext1> vc1;
    if (SUCCEEDED(video_context_.As(&vc1))) {
        vc1->VideoProcessorSetStreamColorSpace1(vp, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vc1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE input{};
        input.RGB_Range = 0; // 0-255
        vc->VideoProcessorSetStreamColorSpace(vp, 0, &input);
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE output{};
        output.YCbCr_Matrix = 1; // BT.709
        output.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        vc->VideoProcessorSetOutputColorSpace(vp, &output);
    }
    return true;
}

bool VideoConverter::init_ayuv_shader(std::string &error)
{
    HRESULT hr = device_->CreateVertexShader(g_bgra_to_ayuv_vs, sizeof(g_bgra_to_ayuv_vs), nullptr, &ayuv_vs_);
    if (SUCCEEDED(hr)) {
        hr = device_->CreatePixelShader(g_bgra_to_ayuv_ps, sizeof(g_bgra_to_ayuv_ps), nullptr, &ayuv_ps_);
    }
    if (FAILED(hr)) {
        error = "failed to create BGRA->AYUV D3D11 shaders: " + hresult_string(hr);
        return false;
    }

    struct AyuvConvertParams {
        uint32_t src_w;
        uint32_t src_h;
        uint32_t dst_w;
        uint32_t dst_h;
    } params{src_width_, src_height_, dst_width_, dst_height_};

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(params);
    cbd.Usage = D3D11_USAGE_IMMUTABLE;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init_data{};
    init_data.pSysMem = &params;
    hr = device_->CreateBuffer(&cbd, &init_data, &ayuv_cb_);
    if (FAILED(hr)) {
        error = "failed to create BGRA->AYUV constant buffer: " + hresult_string(hr);
        return false;
    }
    return true;
}

bool VideoConverter::ensure_texture(ComPtr<ID3D11Texture2D> &texture, const D3D11_TEXTURE2D_DESC &like,
                                    UINT bind_flags)
{
    if (texture) {
        D3D11_TEXTURE2D_DESC existing{};
        texture->GetDesc(&existing);
        if (existing.Width == like.Width && existing.Height == like.Height && existing.Format == like.Format) {
            return true;
        }
        texture.Reset();
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = like.Width;
    desc.Height = like.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = like.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind_flags;
    return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &texture));
}

ID3D11VideoProcessorOutputView *VideoConverter::output_view_for(ID3D11Texture2D *target, bool cache,
                                                                ComPtr<ID3D11VideoProcessorOutputView> &ephemeral)
{
    if (cache) {
        const auto found = output_views_.find(target);
        if (found != output_views_.end()) {
            return found->second.Get();
        }
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    if (FAILED(video_device_->CreateVideoProcessorOutputView(target, enumerator_.Get(), &desc, &view))) {
        return nullptr;
    }
    if (!cache) {
        ephemeral = std::move(view);
        return ephemeral.Get();
    }
    if (output_views_.size() >= 32) {
        output_views_.clear();
    }
    output_views_.emplace(target, view);
    return view.Get();
}

ID3D11RenderTargetView *VideoConverter::ayuv_rtv_for(ID3D11Texture2D *target, bool cache,
                                                     ComPtr<ID3D11RenderTargetView> &ephemeral)
{
    if (cache) {
        const auto found = ayuv_rtvs_.find(target);
        if (found != ayuv_rtvs_.end()) {
            return found->second.Get();
        }
    }
    // D3D11.1 规范：DXGI_FORMAT_AYUV 视频资源的合法 RTV/SRV 视图格式为 DXGI_FORMAT_R8G8B8A8_UNORM（字节顺序 VUYA）。
    D3D11_RENDER_TARGET_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipSlice = 0;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(device_->CreateRenderTargetView(target, &desc, &rtv))) {
        return nullptr;
    }
    if (!cache) {
        ephemeral = std::move(rtv);
        return ephemeral.Get();
    }
    if (ayuv_rtvs_.size() >= 32) {
        ayuv_rtvs_.clear();
    }
    ayuv_rtvs_.emplace(target, rtv);
    return rtv.Get();
}

bool VideoConverter::convert(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error,
                             bool cache_output_view)
{
    if (source == nullptr || target == nullptr) {
        error = "VideoConverter source or target texture is null";
        return false;
    }
    if (target_format_ == DXGI_FORMAT_AYUV) {
        return convert_ayuv(source, target, error, cache_output_view);
    }
    return convert_nv12(source, target, error, cache_output_view);
}

bool VideoConverter::convert_nv12(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error,
                                  bool cache_output_view)
{
    D3D11_TEXTURE2D_DESC source_desc{};
    source->GetDesc(&source_desc);
    if (source_desc.Width < src_width_ || source_desc.Height < src_height_) {
        error = "capture source texture is smaller than VideoConverter input dimensions";
        return false;
    }

    D3D11_TEXTURE2D_DESC target_desc{};
    target->GetDesc(&target_desc);
    if (target_desc.Format != DXGI_FORMAT_NV12 || target_desc.ArraySize != 1 || target_desc.Width < dst_width_
        || target_desc.Height < dst_height_) {
        error = "encoder input texture has an unexpected NV12 layout";
        return false;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_desc{};
    input_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    if (!copy_source_) {
        if (FAILED(video_device_->CreateVideoProcessorInputView(source, enumerator_.Get(), &input_desc,
                                                                &input_view))) {
            copy_source_ = true;
        }
    }
    if (copy_source_) {
        if (!ensure_texture(source_copy_, source_desc, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)) {
            error = "failed to create the intermediate BGRA texture";
            return false;
        }
        context_->CopyResource(source_copy_.Get(), source);
        const HRESULT hr = video_device_->CreateVideoProcessorInputView(source_copy_.Get(), enumerator_.Get(),
                                                                        &input_desc, &input_view);
        if (FAILED(hr)) {
            error = "CreateVideoProcessorInputView failed: " + hresult_string(hr);
            return false;
        }
    }

    ComPtr<ID3D11VideoProcessorOutputView> ephemeral_output_view;
    ID3D11VideoProcessorOutputView *output_view = nullptr;
    if (!copy_target_) {
        output_view = output_view_for(target, cache_output_view, ephemeral_output_view);
        if (output_view == nullptr) {
            copy_target_ = true;
        }
    }
    if (copy_target_) {
        if (!ensure_texture(target_copy_, target_desc, D3D11_BIND_RENDER_TARGET)) {
            error = "failed to create the intermediate NV12 texture";
            return false;
        }
        output_view = output_view_for(target_copy_.Get(), true, ephemeral_output_view);
        if (output_view == nullptr) {
            error = "CreateVideoProcessorOutputView failed";
            return false;
        }
    }

    if (!path_logged_) {
        path_logged_ = true;
        log(PF_LOG_INFO, "color conversion (NV12 4:2:0, %ux%u -> %ux%u): capture texture %s, encoder texture %s",
            src_width_, src_height_, dst_width_, dst_height_,
            copy_source_ ? "copied first (driver refused a direct view)" : "read directly",
            copy_target_ ? "filled through an intermediate copy" : "written directly");
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    const HRESULT hr = video_context_->VideoProcessorBlt(processor_.Get(), output_view, 0, 1, &stream);
    if (FAILED(hr)) {
        error = "VideoProcessorBlt failed: " + hresult_string(hr);
        return false;
    }

    if (copy_target_) {
        context_->CopyResource(target, target_copy_.Get());
    }
    return true;
}

bool VideoConverter::convert_ayuv(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error,
                                  bool cache_output_view)
{
    D3D11_TEXTURE2D_DESC source_desc{};
    source->GetDesc(&source_desc);
    if (source_desc.Width < src_width_ || source_desc.Height < src_height_) {
        error = "capture source texture is smaller than VideoConverter input dimensions";
        return false;
    }

    D3D11_TEXTURE2D_DESC target_desc{};
    target->GetDesc(&target_desc);
    if (target_desc.Format != DXGI_FORMAT_AYUV || target_desc.ArraySize != 1 || target_desc.Width < dst_width_
        || target_desc.Height < dst_height_) {
        error = "encoder input texture has an unexpected AYUV layout";
        return false;
    }

    ComPtr<ID3D11ShaderResourceView> srv;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;

    if (!copy_source_ && (source_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0) {
        if (FAILED(device_->CreateShaderResourceView(source, &srv_desc, &srv))) {
            copy_source_ = true;
        }
    } else {
        copy_source_ = true;
    }
    if (copy_source_) {
        if (!ensure_texture(source_copy_, source_desc, D3D11_BIND_SHADER_RESOURCE)) {
            error = "failed to create intermediate BGRA SRV texture";
            return false;
        }
        context_->CopyResource(source_copy_.Get(), source);
        const HRESULT hr = device_->CreateShaderResourceView(source_copy_.Get(), &srv_desc, &srv);
        if (FAILED(hr)) {
            error = "CreateShaderResourceView(BGRA) failed: " + hresult_string(hr);
            return false;
        }
    }

    ComPtr<ID3D11RenderTargetView> ephemeral_rtv;
    ID3D11RenderTargetView *rtv = nullptr;
    if (!copy_target_) {
        rtv = ayuv_rtv_for(target, cache_output_view, ephemeral_rtv);
        if (rtv == nullptr) {
            copy_target_ = true;
        }
    }
    if (copy_target_) {
        if (!ensure_texture(target_copy_, target_desc, D3D11_BIND_RENDER_TARGET)) {
            error = "failed to create intermediate AYUV render target texture";
            return false;
        }
        rtv = ayuv_rtv_for(target_copy_.Get(), true, ephemeral_rtv);
        if (rtv == nullptr) {
            error = "CreateRenderTargetView(AYUV as R8G8B8A8_UNORM) failed";
            return false;
        }
    }

    if (!path_logged_) {
        path_logged_ = true;
        log(PF_LOG_INFO,
            "color conversion (AYUV 4:4:4 GPU shader, %ux%u -> %ux%u): capture texture %s, encoder texture %s",
            src_width_, src_height_, dst_width_, dst_height_, copy_source_ ? "copied first" : "read directly",
            copy_target_ ? "filled through an intermediate copy" : "written directly");
    }

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(dst_width_);
    vp.Height = static_cast<float>(dst_height_);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->RSSetViewports(1, &vp);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(ayuv_vs_.Get(), nullptr, 0);
    context_->PSSetShader(ayuv_ps_.Get(), nullptr, 0);
    ID3D11Buffer *cb_raw = ayuv_cb_.Get();
    context_->PSSetConstantBuffers(0, 1, &cb_raw);
    ID3D11ShaderResourceView *srv_raw = srv.Get();
    context_->PSSetShaderResources(0, 1, &srv_raw);
    context_->Draw(3, 0);

    // 立即解除绑定，防止编码器映射或后续作为输入纹理时出现资源状态冲突。
    ID3D11ShaderResourceView *null_srv = nullptr;
    context_->PSSetShaderResources(0, 1, &null_srv);
    ID3D11Buffer *null_cb = nullptr;
    context_->PSSetConstantBuffers(0, 1, &null_cb);
    context_->OMSetRenderTargets(0, nullptr, nullptr);

    if (copy_target_) {
        context_->CopyResource(target, target_copy_.Get());
    }
    return true;
}

} // namespace pf::win
