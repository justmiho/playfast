#include "d3d11_renderer.h"

#include "ayuv_ps.h"
#include "nv12_ps.h"
#include "nv12_vs.h"
#include "yuv444_ps.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

std::string hr_error(const char *what, HRESULT hr)
{
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "%s failed: hr=0x%08lx", what, static_cast<unsigned long>(hr));
    return buffer;
}

struct ShaderParams {
    float uv_scale[2];
    float luma_max[2];
    float chroma_max[2];
    float chroma_offset[2];
};

} // namespace

bool D3D11Renderer::init(HWND hwnd, std::string &error, pf_codec preferred_codec, pf_chroma preferred_chroma)
{
    hwnd_ = hwnd;

    // VIDEO_SUPPORT：core 要在这个设备上做硬件视频解码。
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT create_flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, create_flags, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(hr)) {
        error = hr_error("D3D11CreateDevice", hr);
        return false;
    }

    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    hr = device_.As(&dxgi_device);
    if (SUCCEEDED(hr)) {
        hr = dxgi_device->GetAdapter(&adapter);
    }
    if (SUCCEEDED(hr)) {
        hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    }
    if (FAILED(hr)) {
        error = hr_error("getting the DXGI factory", hr);
        return false;
    }

    DXGI_ADAPTER_DESC default_adapter_desc{};
    adapter->GetDesc(&default_adapter_desc);

    // 允许撕裂 = 顶层窗口模式下不等垂直同步就把画面交出去，延迟最低。
    // 嵌入式 WS_CHILD 子窗口始终由 DWM 合成，关闭 ALLOW_TEARING 可避免部分显卡驱动拒绝子窗口撕裂标志。
    const bool is_child_window = (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_CHILD) != 0;
    ComPtr<IDXGIFactory5> factory5;
    if (!is_child_window && SUCCEEDED(factory.As(&factory5))) {
        BOOL allowed = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed)))) {
            allow_tearing_ = allowed != FALSE;
        }
    }

    RECT client{};
    GetClientRect(hwnd_, &client);
    back_width_ = static_cast<UINT>(std::max<LONG>(client.right - client.left, 1));
    back_height_ = static_cast<UINT>(std::max<LONG>(client.bottom - client.top, 1));

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = back_width_;
    desc.Height = back_height_;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;

    // 混合显卡自适应（例如 AMD 核显输出 + NVIDIA/Intel 独显并存的笔记本）：
    // 默认直接使用显示核显（零跨卡拷贝、不唤醒独显）；仅当用户显式请求了核显不支持的硬解能力（如硬件 4:4:4 或 AV1）时，
    // 自动探测具备该硬解能力且支持跨适配器 Flip 交换链的副硬件 GPU。
    if ((preferred_codec != 0 || preferred_chroma != PF_CHROMA_420)
        && pf_can_decode_d3d11(device_.Get(), preferred_codec, preferred_chroma) != PF_OK) {
        for (UINT idx = 0;; ++idx) {
            ComPtr<IDXGIAdapter1> cand_adapter;
            if (factory->EnumAdapters1(idx, &cand_adapter) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_ADAPTER_DESC1 cand_desc{};
            if (FAILED(cand_adapter->GetDesc1(&cand_desc)) || (cand_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                continue;
            }
            if (cand_desc.AdapterLuid.LowPart == default_adapter_desc.AdapterLuid.LowPart
                && cand_desc.AdapterLuid.HighPart == default_adapter_desc.AdapterLuid.HighPart) {
                continue;
            }
            ComPtr<ID3D11Device> cand_dev;
            ComPtr<ID3D11DeviceContext> cand_ctx;
            if (FAILED(D3D11CreateDevice(cand_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, create_flags, levels,
                                         ARRAYSIZE(levels), D3D11_SDK_VERSION, &cand_dev, nullptr, &cand_ctx))) {
                continue;
            }
            if (pf_can_decode_d3d11(cand_dev.Get(), preferred_codec, preferred_chroma) != PF_OK) {
                continue;
            }
            ComPtr<IDXGISwapChain1> cand_swap;
            if (SUCCEEDED(factory->CreateSwapChainForHwnd(cand_dev.Get(), hwnd_, &desc, nullptr, nullptr, &cand_swap))) {
                device_ = std::move(cand_dev);
                context_ = std::move(cand_ctx);
                swapchain_ = std::move(cand_swap);
                break;
            }
        }
    }

    if (!swapchain_) {
        hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &desc, nullptr, nullptr, &swapchain_);
        if (FAILED(hr) && allow_tearing_) {
            allow_tearing_ = false;
            desc.Flags = 0u;
            hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &desc, nullptr, nullptr, &swapchain_);
        }
        if (FAILED(hr)) {
            error = hr_error("CreateSwapChainForHwnd", hr);
            return false;
        }
    }
    // 全屏切换由 SDL 管（无边框窗口），不要 DXGI 的 Alt+Enter 独占全屏。
    factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    hr = device_->CreateVertexShader(g_nv12_vs, sizeof(g_nv12_vs), nullptr, &vertex_shader_);
    if (SUCCEEDED(hr)) {
        hr = device_->CreatePixelShader(g_nv12_ps, sizeof(g_nv12_ps), nullptr, &ps_nv12_);
    }
    if (SUCCEEDED(hr)) {
        hr = device_->CreatePixelShader(g_yuv444_ps, sizeof(g_yuv444_ps), nullptr, &ps_yuv444_);
    }
    if (SUCCEEDED(hr)) {
        hr = device_->CreatePixelShader(g_ayuv_ps, sizeof(g_ayuv_ps), nullptr, &ps_ayuv_);
    }
    if (FAILED(hr)) {
        error = hr_error("creating shaders", hr);
        return false;
    }

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device_->CreateSamplerState(&sampler, &sampler_);
    if (FAILED(hr)) {
        error = hr_error("CreateSamplerState", hr);
        return false;
    }

    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(ShaderParams);
    buffer.Usage = D3D11_USAGE_DEFAULT;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device_->CreateBuffer(&buffer, nullptr, &params_);
    if (FAILED(hr)) {
        error = hr_error("CreateBuffer", hr);
        return false;
    }
    return true;
}

void D3D11Renderer::clear_frame()
{
    luma_view_.Reset();
    chroma_view_.Reset();
    frame_texture_.Reset();
    srv_cache_.clear();
    cached_array_texture_ = nullptr;
    cached_tex_width_ = 0;
    cached_tex_height_ = 0;
    cached_tex_array_size_ = 0;
    cached_tex_dxgi_format_ = DXGI_FORMAT_UNKNOWN;
    active_ps_ = nullptr;
}

bool D3D11Renderer::set_frame(const pf_frame &frame, std::string &error)
{
    if (frame.texture == nullptr) {
        error = "decoded frame texture is null";
        return false;
    }
    if (frame.format != PF_FRAME_FORMAT_D3D11_NV12 && frame.format != PF_FRAME_FORMAT_D3D11_YUV444
        && frame.format != PF_FRAME_FORMAT_D3D11_AYUV) {
        error = "unsupported frame format";
        return false;
    }
    auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
    D3D11_TEXTURE2D_DESC texture_desc{};
    texture->GetDesc(&texture_desc);

    // 检测解码器池变化（分辨率/格式/ArraySize 变了，或 Texture2DArray 换成了新对象）：
    // 先释放旧 SRV 缓存与旧帧引用，避免 COM 引用钉死上一代解码器的整个显存池。
    const bool pool_changed = (texture_desc.Width != cached_tex_width_ || texture_desc.Height != cached_tex_height_
                               || texture_desc.ArraySize != cached_tex_array_size_
                               || texture_desc.Format != cached_tex_dxgi_format_
                               || (texture_desc.ArraySize > 1u && texture != cached_array_texture_));
    if (pool_changed) {
        srv_cache_.clear();
        cached_tex_width_ = texture_desc.Width;
        cached_tex_height_ = texture_desc.Height;
        cached_tex_array_size_ = texture_desc.ArraySize;
        cached_tex_dxgi_format_ = texture_desc.Format;
        cached_array_texture_ = (texture_desc.ArraySize > 1u) ? texture : nullptr;
    }

    ID3D11PixelShader *selected_ps = nullptr;
    if (frame.format == PF_FRAME_FORMAT_D3D11_NV12) {
        selected_ps = ps_nv12_.Get();
    } else if (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) {
        selected_ps = ps_yuv444_.Get();
    } else {
        selected_ps = ps_ayuv_.Get();
    }

    ComPtr<ID3D11ShaderResourceView> luma;
    ComPtr<ID3D11ShaderResourceView> chroma;
    for (const CachedSrvEntry &entry : srv_cache_) {
        if (entry.texture == texture && entry.array_index == frame.array_index && entry.format == frame.format) {
            luma = entry.luma;
            chroma = entry.chroma;
            break;
        }
    }

    if (!luma) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray.MipLevels = 1;
        view.Texture2DArray.FirstArraySlice = frame.array_index;

        HRESULT hr = S_OK;
        if (frame.format == PF_FRAME_FORMAT_D3D11_NV12) {
            view.Texture2DArray.ArraySize = 1;
            view.Format = DXGI_FORMAT_R8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &view, &luma);
            if (SUCCEEDED(hr)) {
                view.Format = DXGI_FORMAT_R8G8_UNORM;
                hr = device_->CreateShaderResourceView(texture, &view, &chroma);
            }
        } else if (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) {
            if (texture_desc.ArraySize < frame.array_index + 3u) {
                error = "YUV444 texture array has fewer than 3 plane slices";
                return false;
            }
            view.Texture2DArray.ArraySize = 3;
            view.Format = DXGI_FORMAT_R8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &view, &luma);
        } else {
            view.Texture2DArray.ArraySize = 1;
            view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &view, &luma);
        }
        if (FAILED(hr)) {
            error = hr_error("CreateShaderResourceView on the decoded texture", hr);
            return false;
        }

        // 单纹理环形池（NVDEC / VPL / AMF 的 2 槽 ring）最多缓存 4 项；D3D11VA 纹理数组池最多缓存 64 项。
        const size_t max_cache = (texture_desc.ArraySize > 1u) ? 64u : 4u;
        if (srv_cache_.size() >= max_cache) {
            srv_cache_.clear();
        }
        srv_cache_.push_back(CachedSrvEntry{texture, frame.array_index, frame.format, luma, chroma});
    }

    const float texture_width = static_cast<float>(texture_desc.Width);
    const float texture_height = static_cast<float>(texture_desc.Height);
    const float width = static_cast<float>(frame.width);
    const float height = static_cast<float>(frame.height);

    ShaderParams params{};
    params.uv_scale[0] = width / texture_width;
    params.uv_scale[1] = height / texture_height;
    params.luma_max[0] = (width - 0.5f) / texture_width;
    params.luma_max[1] = (height - 0.5f) / texture_height;
    params.chroma_max[0] = (width - 1.0f) / texture_width;
    params.chroma_max[1] = (height - 1.0f) / texture_height;
    // NV12 4:2:0 色度样本在水平方向上和偶数列的亮度样本对齐，而双线性采样器以为它在两列亮度中间，差半个亮度像素。
    params.chroma_offset[0] = 0.5f / texture_width;
    params.chroma_offset[1] = 0.0f;
    context_->UpdateSubresource(params_.Get(), 0, nullptr, &params, 0, 0);

    const bool size_changed = frame.width != frame_width_ || frame.height != frame_height_;
    frame_texture_ = texture;
    luma_view_ = luma;
    chroma_view_ = chroma;
    active_ps_ = selected_ps;
    frame_width_ = frame.width;
    frame_height_ = frame.height;
    if (size_changed) {
        update_viewport();
    }
    return true;
}

void D3D11Renderer::update_viewport()
{
    viewport_ = {};
    viewport_.MaxDepth = 1.0f;
    if (frame_width_ == 0 || frame_height_ == 0) {
        viewport_.Width = static_cast<float>(back_width_);
        viewport_.Height = static_cast<float>(back_height_);
        return;
    }
    // 等比缩放，居中，多出来的地方留黑边。
    const float scale = std::min(static_cast<float>(back_width_) / static_cast<float>(frame_width_),
                                 static_cast<float>(back_height_) / static_cast<float>(frame_height_));
    float vw = static_cast<float>(frame_width_) * scale;
    float vh = static_cast<float>(frame_height_) * scale;
    // 当远程编码分辨率已按控制端视口适配到 1:1（或因 NV12 偶数对齐仅差 1..2 px）时，
    // 直接锁定整数视口尺寸与整数像素起点，保证纹素中心 (n + 0.5) 与屏幕像素中心严格 1:1 对齐、消除半像素双线性模糊。
    if (frame_width_ <= back_width_ && frame_height_ <= back_height_
        && std::abs(vw - static_cast<float>(frame_width_)) <= 2.0f
        && std::abs(vh - static_cast<float>(frame_height_)) <= 2.0f) {
        vw = static_cast<float>(frame_width_);
        vh = static_cast<float>(frame_height_);
    } else {
        vw = std::round(vw);
        vh = std::round(vh);
    }
    viewport_.Width = std::max(vw, 1.0f);
    viewport_.Height = std::max(vh, 1.0f);
    viewport_.TopLeftX = std::floor((static_cast<float>(back_width_) - viewport_.Width) * 0.5f);
    viewport_.TopLeftY = std::floor((static_cast<float>(back_height_) - viewport_.Height) * 0.5f);
}

bool D3D11Renderer::resize_if_needed(std::string &error)
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    const UINT width = static_cast<UINT>(std::max<LONG>(client.right - client.left, 1));
    const UINT height = static_cast<UINT>(std::max<LONG>(client.bottom - client.top, 1));

    if (width != back_width_ || height != back_height_ || !target_view_) {
        if (width != back_width_ || height != back_height_) {
            context_->OMSetRenderTargets(0, nullptr, nullptr);
            target_view_.Reset();
            const HRESULT hr = swapchain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN,
                                                         allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
            if (FAILED(hr)) {
                error = hr_error("ResizeBuffers", hr);
                return false;
            }
            back_width_ = width;
            back_height_ = height;
        }
        ComPtr<ID3D11Texture2D> back_buffer;
        HRESULT hr = swapchain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (SUCCEEDED(hr)) {
            hr = device_->CreateRenderTargetView(back_buffer.Get(), nullptr, &target_view_);
        }
        if (FAILED(hr)) {
            error = hr_error("creating the back buffer view", hr);
            return false;
        }
        update_viewport();
    }
    return true;
}

void D3D11Renderer::draw()
{
    // flip-model 下每次 present 之后绑定会被解除，所以每帧都重新绑。
    ID3D11RenderTargetView *target = target_view_.Get();
    context_->OMSetRenderTargets(1, &target, nullptr);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    context_->ClearRenderTargetView(target, black);

    if (luma_view_ && active_ps_ != nullptr) {
        context_->RSSetViewports(1, &viewport_);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
        context_->PSSetShader(active_ps_, nullptr, 0);
        ID3D11Buffer *params = params_.Get();
        context_->VSSetConstantBuffers(0, 1, &params);
        context_->PSSetConstantBuffers(0, 1, &params);
        ID3D11ShaderResourceView *views[2] = {luma_view_.Get(), chroma_view_.Get()};
        context_->PSSetShaderResources(0, 2, views);
        ID3D11SamplerState *sampler = sampler_.Get();
        context_->PSSetSamplers(0, 1, &sampler);
        context_->Draw(3, 0);

        // 解绑，免得解码器下次往这张纹理里写的时候它还挂在着色器输入上。
        ID3D11ShaderResourceView *none[2] = {nullptr, nullptr};
        context_->PSSetShaderResources(0, 2, none);
    }
}

bool D3D11Renderer::render(std::string &error)
{
    if (!resize_if_needed(error)) {
        return false;
    }
    draw();

    // 不等垂直同步：画面一到就交给合成器。
    const HRESULT hr = swapchain_->Present(0, allow_tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0u);
    if (FAILED(hr)) {
        error = hr_error("Present", hr);
        return false;
    }
    return true;
}

bool D3D11Renderer::save_bmp(const char *path, std::string &error)
{
    if (!resize_if_needed(error)) {
        return false;
    }
    draw(); // present 之后后备缓冲的内容不保证还在，所以重画一遍再读

    ComPtr<ID3D11Texture2D> back_buffer;
    HRESULT hr = swapchain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (FAILED(hr)) {
        error = hr_error("GetBuffer", hr);
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    hr = device_->CreateTexture2D(&desc, nullptr, &staging);
    if (FAILED(hr)) {
        error = hr_error("creating the readback texture", hr);
        return false;
    }
    context_->CopyResource(staging.Get(), back_buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        error = hr_error("mapping the readback texture", hr);
        return false;
    }

    // 32 位 BGRA，高度写成负数表示从上到下，正好和后备缓冲的内存布局一样。
    BITMAPFILEHEADER file_header{};
    BITMAPINFOHEADER info_header{};
    const DWORD row_bytes = desc.Width * 4;
    file_header.bfType = 0x4d42;
    file_header.bfOffBits = sizeof(file_header) + sizeof(info_header);
    file_header.bfSize = file_header.bfOffBits + row_bytes * desc.Height;
    info_header.biSize = sizeof(info_header);
    info_header.biWidth = static_cast<LONG>(desc.Width);
    info_header.biHeight = -static_cast<LONG>(desc.Height);
    info_header.biPlanes = 1;
    info_header.biBitCount = 32;
    info_header.biCompression = BI_RGB;

    bool ok = false;
    FILE *file = nullptr;
    if (fopen_s(&file, path, "wb") == 0 && file != nullptr) {
        ok = std::fwrite(&file_header, sizeof(file_header), 1, file) == 1
            && std::fwrite(&info_header, sizeof(info_header), 1, file) == 1;
        for (UINT y = 0; ok && y < desc.Height; ++y) {
            const auto *row = static_cast<const unsigned char *>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
            ok = std::fwrite(row, row_bytes, 1, file) == 1;
        }
        std::fclose(file);
    }
    context_->Unmap(staging.Get(), 0);
    if (!ok) {
        error = std::string("could not write ") + path;
    }
    return ok;
}

bool D3D11Renderer::window_to_frame(float window_x, float window_y, float &frame_x, float &frame_y) const
{
    if (frame_width_ == 0 || viewport_.Width <= 0.0f || viewport_.Height <= 0.0f) {
        return false;
    }
    const float u = (window_x - viewport_.TopLeftX) / viewport_.Width;
    const float v = (window_y - viewport_.TopLeftY) / viewport_.Height;
    if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) {
        return false;
    }
    frame_x = u * static_cast<float>(frame_width_);
    frame_y = v * static_cast<float>(frame_height_);
    return true;
}
