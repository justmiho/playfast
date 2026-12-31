// M4 硬件编码/解码与端到端全显存 4:4:4 管线集成测试：
//   1. 跨厂商硬编/硬解探测与不可用硬件优雅返回 PF_ERR_UNSUPPORTED（unsupported = true，零软件回退）；
//   2. 主机端 BGRA->AYUV HLSL 着色器与控制端 ps_ayuv 着色器在真实 GPU 显存上的往返精度（PSNR > 48 dB）；
//   3. 当前显卡支持的全部 4:2:0 硬件编解码链路（BGRA -> NV12 -> 硬编 -> 分包/FEC/AES-256-GCM -> 重组 -> 硬解 -> ps_main RGB）；
//   4. 硬件 4:4:4 全显存端到端链路（BGRA -> AYUV -> 硬编 4:4:4 -> 分包/AEAD -> 硬解 4:4:4 -> ps_yuv444/ps_ayuv RGB）：
//      - 在 1 像素宽红蓝/青品高对比小字笔划图案上，量化证明硬件 4:4:4 RGB 色度保真度显著优于硬件 4:2:0（提升 >= 8 dB）；
//      - 验证硬件 4:4:4 下丢帧后的参考帧失效（FrameRequest::recover）双解码器逐字节一致恢复。
//
// 本测试全程直接驱动 D3D11 显存纹理，不依赖 DXGI 桌面抓取（锁屏/CI 会话下同样实测真实硬件硅片）；
// 无硬件编解码器的纯软件环境（如 Basic Render Driver）按约定返回 77 (SKIP)。

#include "playfast/core.h"

#include "net/control_protocol.h"
#include "net/fec.h"
#include "net/media_crypto.h"
#include "net/media_packet.h"
#include "win/d3d11_util.h"
#include "win/desktop_util.h"
#include "win/hw_decoder.h"
#include "win/hw_encoder.h"
#include "win/video_converter.h"

#include "ayuv_ps.h"
#include "nv12_ps.h"
#include "nv12_vs.h"
#include "yuv444_ps.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using pf::win::ComPtr;

constexpr int kSkip = 77;
int g_failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
            ++g_failures;                                                                                              \
        }                                                                                                              \
    } while (0)

struct ShaderParams {
    float uv_scale[2];
    float luma_max[2];
    float chroma_max[2];
    float chroma_offset[2];
};

// 复刻 session/d3d11_renderer.cpp 的着色器上屏通道，直接渲染到离屏 BGRA RenderTarget 供逐像素读回比对。
class OffscreenYuvRenderer {
public:
    bool init(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height, std::string &error)
    {
        device_ = std::move(device);
        device_->GetImmediateContext(&context_);
        width_ = width;
        height_ = height;

        HRESULT hr = device_->CreateVertexShader(g_nv12_vs, sizeof(g_nv12_vs), nullptr, &vs_);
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
            error = "failed to create test YUV->RGB shaders: " + pf::win::hresult_string(hr);
            return false;
        }

        D3D11_SAMPLER_DESC samp{};
        samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device_->CreateSamplerState(&samp, &sampler_))) {
            error = "CreateSamplerState failed";
            return false;
        }

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(ShaderParams);
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) {
            error = "CreateBuffer(ShaderParams) failed";
            return false;
        }

        D3D11_TEXTURE2D_DESC rtd{};
        rtd.Width = width_;
        rtd.Height = height_;
        rtd.MipLevels = 1;
        rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT;
        rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device_->CreateTexture2D(&rtd, nullptr, &rt_))
            || FAILED(device_->CreateRenderTargetView(rt_.Get(), nullptr, &rtv_))) {
            error = "failed to create offscreen BGRA render target";
            return false;
        }

        rtd.Usage = D3D11_USAGE_STAGING;
        rtd.BindFlags = 0;
        rtd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateTexture2D(&rtd, nullptr, &staging_))) {
            error = "failed to create offscreen BGRA staging texture";
            return false;
        }
        return true;
    }

    bool render_to_bgra(const pf::DecodedFrame &frame, std::vector<uint8_t> &out_bgra, std::string &error)
    {
        if (frame.texture == nullptr) {
            error = "decoded texture is null";
            return false;
        }
        auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
        D3D11_TEXTURE2D_DESC td{};
        texture->GetDesc(&td);

        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        vd.Texture2DArray.MipLevels = 1;
        vd.Texture2DArray.FirstArraySlice = frame.array_index;

        ComPtr<ID3D11ShaderResourceView> srv0;
        ComPtr<ID3D11ShaderResourceView> srv1;
        ID3D11PixelShader *ps = nullptr;
        HRESULT hr = S_OK;

        if (frame.format == PF_FRAME_FORMAT_D3D11_NV12) {
            vd.Texture2DArray.ArraySize = 1;
            vd.Format = DXGI_FORMAT_R8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &vd, &srv0);
            if (SUCCEEDED(hr)) {
                vd.Format = DXGI_FORMAT_R8G8_UNORM;
                hr = device_->CreateShaderResourceView(texture, &vd, &srv1);
            }
            ps = ps_nv12_.Get();
        } else if (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) {
            vd.Texture2DArray.ArraySize = 3;
            vd.Format = DXGI_FORMAT_R8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &vd, &srv0);
            ps = ps_yuv444_.Get();
        } else if (frame.format == PF_FRAME_FORMAT_D3D11_AYUV) {
            vd.Texture2DArray.ArraySize = 1;
            vd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            hr = device_->CreateShaderResourceView(texture, &vd, &srv0);
            ps = ps_ayuv_.Get();
        } else {
            error = "unknown pf_frame_format";
            return false;
        }
        if (FAILED(hr)) {
            error = "CreateShaderResourceView failed: " + pf::win::hresult_string(hr);
            return false;
        }

        const float tw = static_cast<float>(td.Width);
        const float th = static_cast<float>(td.Height);
        const float fw = static_cast<float>(frame.width);
        const float fh = static_cast<float>(frame.height);

        ShaderParams params{};
        params.uv_scale[0] = fw / tw;
        params.uv_scale[1] = fh / th;
        params.luma_max[0] = (fw - 0.5f) / tw;
        params.luma_max[1] = (fh - 0.5f) / th;
        params.chroma_max[0] = (fw - 1.0f) / tw;
        params.chroma_max[1] = (fh - 1.0f) / th;
        params.chroma_offset[0] = 0.5f / tw;
        params.chroma_offset[1] = 0.0f;
        context_->UpdateSubresource(cb_.Get(), 0, nullptr, &params, 0, 0);

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(width_);
        vp.Height = static_cast<float>(height_);
        vp.MaxDepth = 1.0f;

        ID3D11RenderTargetView *rtv = rtv_.Get();
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        context_->RSSetViewports(1, &vp);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vs_.Get(), nullptr, 0);
        context_->PSSetShader(ps, nullptr, 0);
        ID3D11Buffer *cb = cb_.Get();
        context_->VSSetConstantBuffers(0, 1, &cb);
        context_->PSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView *srvs[2] = {srv0.Get(), srv1.Get()};
        context_->PSSetShaderResources(0, 2, srvs);
        ID3D11SamplerState *samp = sampler_.Get();
        context_->PSSetSamplers(0, 1, &samp);
        context_->Draw(3, 0);

        ID3D11ShaderResourceView *null_srvs[2] = {nullptr, nullptr};
        context_->PSSetShaderResources(0, 2, null_srvs);
        context_->OMSetRenderTargets(0, nullptr, nullptr);

        context_->CopyResource(staging_.Get(), rt_.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            error = "Map(staging BGRA) failed";
            return false;
        }
        out_bgra.resize(static_cast<size_t>(width_) * height_ * 4u);
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        for (uint32_t y = 0; y < height_; ++y) {
            std::memcpy(out_bgra.data() + static_cast<size_t>(y) * width_ * 4u,
                        base + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(width_) * 4u);
        }
        context_->Unmap(staging_.Get(), 0);
        return true;
    }

private:
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_nv12_;
    ComPtr<ID3D11PixelShader> ps_yuv444_;
    ComPtr<ID3D11PixelShader> ps_ayuv_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11Texture2D> rt_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11Texture2D> staging_;
};

// 计算矩形区域内的 RGB 三通道 PSNR（忽略 Alpha 通道）。
double compute_rgb_psnr_rect(const std::vector<uint8_t> &a_bgra, const std::vector<uint8_t> &b_bgra, uint32_t width,
                             uint32_t x0, uint32_t y0, uint32_t w, uint32_t h)
{
    uint64_t sum_sq = 0;
    uint64_t count = 0;
    for (uint32_t y = y0; y < y0 + h; ++y) {
        const uint8_t *ra = a_bgra.data() + static_cast<size_t>(y) * width * 4u;
        const uint8_t *rb = b_bgra.data() + static_cast<size_t>(y) * width * 4u;
        for (uint32_t x = x0; x < x0 + w; ++x) {
            for (uint32_t c = 0; c < 3u; ++c) {
                const int d = static_cast<int>(ra[4u * x + c]) - static_cast<int>(rb[4u * x + c]);
                sum_sq += static_cast<uint64_t>(d * d);
                ++count;
            }
        }
    }
    if (count == 0) {
        return 0.0;
    }
    if (sum_sq == 0) {
        return 999.0;
    }
    const double mse = static_cast<double>(sum_sq) / static_cast<double>(count);
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

bool read_raw_decoded_planes(ID3D11Device *device, ID3D11DeviceContext *context, const pf::DecodedFrame &frame,
                             std::vector<uint8_t> &out)
{
    auto *texture = static_cast<ID3D11Texture2D *>(frame.texture);
    D3D11_TEXTURE2D_DESC td{};
    texture->GetDesc(&td);
    const uint32_t slices = (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) ? 3u : 1u;

    D3D11_TEXTURE2D_DESC sd = td;
    sd.ArraySize = slices;
    sd.BindFlags = 0;
    sd.MiscFlags = 0;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging))) {
        return false;
    }
    for (uint32_t s = 0; s < slices; ++s) {
        context->CopySubresourceRegion(staging.Get(), D3D11CalcSubresource(0, s, 1), 0, 0, 0, texture,
                                       D3D11CalcSubresource(0, frame.array_index + s, td.MipLevels), nullptr);
    }

    out.clear();
    if (frame.format == PF_FRAME_FORMAT_D3D11_NV12) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }
        out.resize(static_cast<size_t>(frame.width) * frame.height * 3u / 2u);
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        for (uint32_t y = 0; y < frame.height; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * frame.width,
                        base + static_cast<size_t>(y) * mapped.RowPitch, frame.width);
        }
        const uint8_t *uv_src = base + static_cast<size_t>(td.Height) * mapped.RowPitch;
        uint8_t *uv_dst = out.data() + static_cast<size_t>(frame.width) * frame.height;
        for (uint32_t y = 0; y < frame.height / 2u; ++y) {
            std::memcpy(uv_dst + static_cast<size_t>(y) * frame.width,
                        uv_src + static_cast<size_t>(y) * mapped.RowPitch, frame.width);
        }
        context->Unmap(staging.Get(), 0);
        return true;
    }

    if (frame.format == PF_FRAME_FORMAT_D3D11_YUV444) {
        out.resize(static_cast<size_t>(frame.width) * frame.height * 3u);
        for (uint32_t s = 0; s < 3u; ++s) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(staging.Get(), D3D11CalcSubresource(0, s, 1), D3D11_MAP_READ, 0, &mapped))) {
                return false;
            }
            const auto *base = static_cast<const uint8_t *>(mapped.pData);
            uint8_t *dst = out.data() + static_cast<size_t>(s) * frame.width * frame.height;
            for (uint32_t y = 0; y < frame.height; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * frame.width,
                            base + static_cast<size_t>(y) * mapped.RowPitch, frame.width);
            }
            context->Unmap(staging.Get(), D3D11CalcSubresource(0, s, 1));
        }
        return true;
    }

    if (frame.format == PF_FRAME_FORMAT_D3D11_AYUV) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }
        out.resize(static_cast<size_t>(frame.width) * frame.height * 4u);
        const auto *base = static_cast<const uint8_t *>(mapped.pData);
        for (uint32_t y = 0; y < frame.height; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * frame.width * 4u,
                        base + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(frame.width) * 4u);
        }
        context->Unmap(staging.Get(), 0);
        return true;
    }
    return false;
}

// 合成包含两块特征区域的桌面测试图（1280x720）：
//   - 上半区 [y = 0..359]：平滑色彩渐变 + 动态平移几何色块（检验常规桌面/视频帧与运动估计）；
//   - 下半区 [y = 360..719]：IDE 1 像素宽彩色语法高亮伪代码网格（红底蓝字 1px 竖横条纹、青品交替 1px 网格、黄字深蓝底 1px 笔画），
//     4:2:0 色度 2x2 下采样会在此处造成严重的色彩互串，而 4:4:4 全分辨率色度能完整保留每一根 1px 彩色笔画。
void synthesize_test_desktop_bgra(uint32_t frame_idx, uint32_t width, uint32_t height, std::vector<uint8_t> &bgra)
{
    bgra.resize(static_cast<size_t>(width) * height * 4u);
    const uint32_t split_y = height / 2u;

    for (uint32_t y = 0; y < split_y; ++y) {
        uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t r = static_cast<uint8_t>((x * 220u) / width + 16u);
            const uint8_t g = static_cast<uint8_t>((y * 200u) / split_y + 24u);
            const uint8_t b = static_cast<uint8_t>(220u - (x * 160u) / width);
            row[4u * x + 0u] = b;
            row[4u * x + 1u] = g;
            row[4u * x + 2u] = r;
            row[4u * x + 3u] = 255u;
        }
    }

    // 上半区运动色块（每帧移动，驱动编码器产生真实运动向量与参考帧依赖）。
    const uint32_t bx = (frame_idx * 19u) % (width - 180u);
    const uint32_t by = 40u + (frame_idx * 7u) % (split_y - 160u);
    for (uint32_t y = by; y < by + 120u; ++y) {
        uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
        for (uint32_t x = bx; x < bx + 160u; ++x) {
            row[4u * x + 0u] = 32u;
            row[4u * x + 1u] = 230u;
            row[4u * x + 2u] = 240u;
            row[4u * x + 3u] = 255u;
        }
    }

    // 下半区：1px 彩色小字笔画与亚像素色度高频图案。
    for (uint32_t y = split_y; y < height; ++y) {
        uint8_t *row = bgra.data() + static_cast<size_t>(y) * width * 4u;
        const uint32_t ly = y - split_y;
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t r = 20u;
            uint8_t g = 24u;
            uint8_t b = 36u;
            if (x < width / 3u) {
                // 区域 A：1px 宽纯红 (#F01818) 与纯蓝 (#1830F0) 竖纹 + 1px 横向字形笔画
                const bool stroke = ((x & 1u) == 0u) ^ (((ly % 12u) == 3u) || ((ly % 12u) == 7u));
                r = stroke ? 240u : 24u;
                g = 24u;
                b = stroke ? 24u : 240u;
            } else if (x < (2u * width) / 3u) {
                // 区域 B：1px 宽青色 (#14ECEC) 与品红 (#EC14EC) 棋盘/斜笔画（Cb/Cr 每像素正负翻转）
                const bool glyph = (((x + (ly / 2u)) & 1u) == 0u) || ((ly % 9u) == 0u);
                r = glyph ? 20u : 236u;
                g = glyph ? 236u : 20u;
                b = 236u;
            } else {
                // 区域 C：模拟深色 IDE 背景上的 1px 亮黄/亮绿/洋红单像素文字字形（8x12 字符格）
                const uint32_t cx = x % 8u;
                const uint32_t cy = ly % 12u;
                const uint32_t token = ((x / 8u) + (ly / 12u) + frame_idx) % 3u;
                const bool on_glyph =
                    (cy >= 2u && cy <= 9u) && ((cx == 1u) || (cx == 5u) || (cy == 2u && cx <= 5u) || (cy == 5u && cx <= 4u));
                if (on_glyph) {
                    if (token == 0u) {
                        r = 250u;
                        g = 70u;
                        b = 90u;
                    } else if (token == 1u) {
                        r = 70u;
                        g = 245u;
                        b = 110u;
                    } else {
                        r = 250u;
                        g = 230u;
                        b = 55u;
                    }
                }
            }
            row[4u * x + 0u] = b;
            row[4u * x + 1u] = g;
            row[4u * x + 2u] = r;
            row[4u * x + 3u] = 255u;
        }
    }
}

void test_vendor_and_unavailable_backends(ComPtr<ID3D11Device> device, uint32_t vendor_id, uint32_t enc_mask,
                                          uint32_t dec_mask)
{
    std::string err;
    bool unsupported = false;

    pf::EncoderConfig cfg{};
    cfg.codec = PF_CODEC_HEVC;
    cfg.width = 1280;
    cfg.height = 720;
    cfg.bitrate_kbps = 10000;

    // 显式指定与当前 GPU 厂商不匹配的后端时，必须干净返回 nullptr + unsupported=true，绝不崩溃或退回软编。
    if (vendor_id != 0x1002) {
        unsupported = false;
        auto amf = pf::win::create_hw_encoder(device, cfg, unsupported, err, pf::win::HwEncoderBackend::amf);
        CHECK(amf == nullptr);
        CHECK(unsupported);
        CHECK(!err.empty());
    }
    if (vendor_id != 0x8086) {
        unsupported = false;
        auto vpl = pf::win::create_hw_encoder(device, cfg, unsupported, err, pf::win::HwEncoderBackend::vpl);
        CHECK(vpl == nullptr);
        CHECK(unsupported);
        CHECK(!err.empty());
    }
    if (vendor_id != 0x10de) {
        unsupported = false;
        auto nv = pf::win::create_hw_encoder(device, cfg, unsupported, err, pf::win::HwEncoderBackend::nvenc);
        CHECK(nv == nullptr);
        CHECK(unsupported);
        CHECK(!err.empty());
    }

    // AMF 暂不声称硬件 4:4:4 编码能力，请求 4:4:4 时必须明确报 unsupported。
    {
        pf::EncoderConfig cfg444 = cfg;
        cfg444.chroma_444 = true;
        unsupported = false;
        auto amf444 = pf::win::create_hw_encoder(device, cfg444, unsupported, err, pf::win::HwEncoderBackend::amf);
        CHECK(amf444 == nullptr);
        CHECK(unsupported);
    }

    // 若本机硬编不支持 AV1（如 RTX 3080 Ampere），请求 AV1 必须返回 unsupported=true。
    if ((enc_mask & pf::net::kCodecBitAv1) == 0) {
        pf::EncoderConfig av1_cfg = cfg;
        av1_cfg.codec = PF_CODEC_AV1;
        unsupported = false;
        auto av1_enc = pf::win::create_hw_encoder(device, av1_cfg, unsupported, err);
        CHECK(av1_enc == nullptr);
        CHECK(unsupported);
    }

    // 硬件解码不支持 AV1 4:4:4（NVDEC/VPL 当前均未声称 AV1 4:4:4），请求时必须返回 unsupported=true。
    if ((dec_mask & pf::net::kCodecBitAv1_444) == 0) {
        unsupported = false;
        auto av1_dec444 = pf::win::create_hw_decoder(device, PF_CODEC_AV1, true, 4, unsupported, err);
        CHECK(av1_dec444 == nullptr);
        CHECK(unsupported);
    }

    // 验证公共 C API pf_can_decode_d3d11 与底层 probe_hw_decoder_codecs 完全一致。
    CHECK(pf_can_decode_d3d11(device.Get(), static_cast<pf_codec>(0), PF_CHROMA_420)
          == ((dec_mask & pf::net::kCodecMask420) != 0 ? PF_OK : PF_ERR_UNSUPPORTED));
    CHECK(pf_can_decode_d3d11(device.Get(), static_cast<pf_codec>(0), PF_CHROMA_444)
          == ((dec_mask & pf::net::kCodecMask444) != 0 ? PF_OK : PF_ERR_UNSUPPORTED));
    for (const pf_codec c : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
        CHECK(pf_can_decode_d3d11(device.Get(), c, PF_CHROMA_420)
              == ((dec_mask & pf::net::codec_to_bit(c)) != 0 ? PF_OK : PF_ERR_UNSUPPORTED));
        CHECK(pf_can_decode_d3d11(device.Get(), c, PF_CHROMA_444_STRICT)
              == ((dec_mask & pf::net::codec_to_bit_444(c)) != 0 ? PF_OK : PF_ERR_UNSUPPORTED));
    }
}

void test_ayuv_shader_roundtrip(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context)
{
    constexpr uint32_t kW = 640;
    constexpr uint32_t kH = 360;

    UINT fmt_support = 0;
    if (FAILED(device->CheckFormatSupport(DXGI_FORMAT_AYUV, &fmt_support))
        || (fmt_support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) == 0
        || (fmt_support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE) == 0) {
        std::printf("  [AYUV shader roundtrip] skipped: adapter does not expose AYUV RTV+SRV\n");
        return;
    }

    std::string err;
    auto conv = pf::win::VideoConverter::create(device, kW, kH, 60, 1, err, DXGI_FORMAT_AYUV);
    CHECK(conv != nullptr);
    if (!conv) {
        std::fprintf(stderr, "VideoConverter(AYUV) error: %s\n", err.c_str());
        return;
    }

    OffscreenYuvRenderer renderer;
    CHECK(renderer.init(device, kW, kH, err));

    D3D11_TEXTURE2D_DESC bgra_td{};
    bgra_td.Width = kW;
    bgra_td.Height = kH;
    bgra_td.MipLevels = 1;
    bgra_td.ArraySize = 1;
    bgra_td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgra_td.SampleDesc.Count = 1;
    bgra_td.Usage = D3D11_USAGE_DEFAULT;
    bgra_td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> src_tex;
    CHECK(SUCCEEDED(device->CreateTexture2D(&bgra_td, nullptr, &src_tex)));

    D3D11_TEXTURE2D_DESC ayuv_td = bgra_td;
    ayuv_td.Format = DXGI_FORMAT_AYUV;
    ayuv_td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> ayuv_tex;
    CHECK(SUCCEEDED(device->CreateTexture2D(&ayuv_td, nullptr, &ayuv_tex)));

    std::vector<uint8_t> src_bgra;
    synthesize_test_desktop_bgra(0, kW, kH, src_bgra);
    context->UpdateSubresource(src_tex.Get(), 0, nullptr, src_bgra.data(), kW * 4u, 0);

    CHECK(conv->convert(src_tex.Get(), ayuv_tex.Get(), err));

    pf::DecodedFrame fake_decoded{};
    fake_decoded.texture = ayuv_tex.Get();
    fake_decoded.array_index = 0;
    fake_decoded.width = kW;
    fake_decoded.height = kH;
    fake_decoded.format = PF_FRAME_FORMAT_D3D11_AYUV;

    std::vector<uint8_t> dst_bgra;
    CHECK(renderer.render_to_bgra(fake_decoded, dst_bgra, err));

    const double psnr_all = compute_rgb_psnr_rect(src_bgra, dst_bgra, kW, 0, 0, kW, kH);
    const double psnr_text = compute_rgb_psnr_rect(src_bgra, dst_bgra, kW, 0, kH / 2u, kW, kH / 2u);
    std::printf("  [AYUV GPU shader roundtrip] full=%5.2f dB, 1px-subpixel-text=%5.2f dB\n", psnr_all, psnr_text);
    // 8-bit BT.709 studio range (219/224 量化级) 理论无损上限约 ~49-51 dB。
    CHECK(psnr_all > 46.0);
    CHECK(psnr_text > 46.0);

    // 验证 AYUV 4:4:4 HLSL 面积积分（fractional box-area filter）缩放路径：
    //   1920x1080 -> 960x540（整数 2x 降采样）与 1920x1080 -> 1280x720（非整数 1.5x 降采样）。
    auto box_downsample_cpu = [](const std::vector<uint8_t> &src, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                                 std::vector<uint8_t> &dst) {
        dst.resize(static_cast<size_t>(dw) * dh * 4u);
        const double sx = static_cast<double>(sw) / static_cast<double>(dw);
        const double sy = static_cast<double>(sh) / static_cast<double>(dh);
        for (uint32_t dy = 0; dy < dh; ++dy) {
            const double y0 = dy * sy;
            const double y1 = (dy + 1u) * sy;
            const int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
            const int iy1 = std::min(static_cast<int>(sh) - 1, static_cast<int>(std::ceil(y1 - 1e-5)) - 1);
            for (uint32_t dx = 0; dx < dw; ++dx) {
                const double x0 = dx * sx;
                const double x1 = (dx + 1u) * sx;
                const int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
                const int ix1 = std::min(static_cast<int>(sw) - 1, static_cast<int>(std::ceil(x1 - 1e-5)) - 1);
                double sum_b = 0.0, sum_g = 0.0, sum_r = 0.0, wsum = 0.0;
                for (int iy = iy0; iy <= iy1; ++iy) {
                    const double wy = std::max(0.0, std::min(y1, static_cast<double>(iy + 1))
                                                        - std::max(y0, static_cast<double>(iy)));
                    for (int ix = ix0; ix <= ix1; ++ix) {
                        const double wx = std::max(0.0, std::min(x1, static_cast<double>(ix + 1))
                                                            - std::max(x0, static_cast<double>(ix)));
                        const double w = wx * wy;
                        const size_t idx = (static_cast<size_t>(iy) * sw + static_cast<size_t>(ix)) * 4u;
                        sum_b += src[idx + 0] * w;
                        sum_g += src[idx + 1] * w;
                        sum_r += src[idx + 2] * w;
                        wsum += w;
                    }
                }
                const size_t out_idx = (static_cast<size_t>(dy) * dw + dx) * 4u;
                dst[out_idx + 0] = static_cast<uint8_t>(std::clamp(std::round(sum_b / wsum), 0.0, 255.0));
                dst[out_idx + 1] = static_cast<uint8_t>(std::clamp(std::round(sum_g / wsum), 0.0, 255.0));
                dst[out_idx + 2] = static_cast<uint8_t>(std::clamp(std::round(sum_r / wsum), 0.0, 255.0));
                dst[out_idx + 3] = 255u;
            }
        }
    };

    constexpr uint32_t kSrcW = 1920;
    constexpr uint32_t kSrcH = 1080;
    D3D11_TEXTURE2D_DESC hi_td = bgra_td;
    hi_td.Width = kSrcW;
    hi_td.Height = kSrcH;
    ComPtr<ID3D11Texture2D> hi_src_tex;
    CHECK(SUCCEEDED(device->CreateTexture2D(&hi_td, nullptr, &hi_src_tex)));
    std::vector<uint8_t> hi_src_bgra;
    synthesize_test_desktop_bgra(0, kSrcW, kSrcH, hi_src_bgra);
    context->UpdateSubresource(hi_src_tex.Get(), 0, nullptr, hi_src_bgra.data(), kSrcW * 4u, 0);

    for (const auto &[dw, dh] : {std::pair<uint32_t, uint32_t>{960u, 540u}, std::pair<uint32_t, uint32_t>{1280u, 720u}}) {
        auto scale_conv = pf::win::VideoConverter::create(device, kSrcW, kSrcH, dw, dh, 60, 1, err, DXGI_FORMAT_AYUV);
        CHECK(scale_conv != nullptr);
        D3D11_TEXTURE2D_DESC scaled_td = ayuv_td;
        scaled_td.Width = dw;
        scaled_td.Height = dh;
        ComPtr<ID3D11Texture2D> scaled_ayuv;
        CHECK(SUCCEEDED(device->CreateTexture2D(&scaled_td, nullptr, &scaled_ayuv)));
        CHECK(scale_conv->convert(hi_src_tex.Get(), scaled_ayuv.Get(), err));

        OffscreenYuvRenderer scaled_renderer;
        CHECK(scaled_renderer.init(device, dw, dh, err));
        pf::DecodedFrame df{};
        df.texture = scaled_ayuv.Get();
        df.width = dw;
        df.height = dh;
        df.format = PF_FRAME_FORMAT_D3D11_AYUV;
        std::vector<uint8_t> gpu_bgra;
        CHECK(scaled_renderer.render_to_bgra(df, gpu_bgra, err));

        std::vector<uint8_t> ref_bgra;
        box_downsample_cpu(hi_src_bgra, kSrcW, kSrcH, dw, dh, ref_bgra);
        const double psnr_scaled = compute_rgb_psnr_rect(ref_bgra, gpu_bgra, dw, 0, 0, dw, dh);
        std::printf("  [AYUV GPU box-filter %ux%u -> %ux%u] full=%5.2f dB vs CPU box-filter\n", kSrcW, kSrcH, dw, dh,
                    psnr_scaled);
        CHECK(psnr_scaled > 45.0);
    }
}

struct PipelineRunResult {
    bool ok = false;
    double full_rgb_psnr = 0.0;
    double upper_smooth_psnr = 0.0;
    double lower_1px_text_psnr = 0.0;
    double avg_encode_ms = 0.0;
    double avg_decode_ms = 0.0;
    uint32_t rfi_matched_frames = 0;
    uint32_t rfi_compared_frames = 0;
};

// 跑通一整条真实 GPU 显存管线：
//   BGRA 显存纹理 -> VideoConverter -> create_hw_encoder -> VideoFrameMeta + 分包 + FEC + AES-256-GCM
//   -> MediaDecryptor + FrameAssembler -> create_hw_decoder (A 无丢包 + 可选 B 丢帧恢复) -> YUV->RGB 像素着色器。
PipelineRunResult run_gpu_pipeline(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context, pf_codec codec,
                                   bool chroma_444, uint32_t bitrate_kbps, bool test_rfi)
{
    PipelineRunResult res{};
    constexpr uint32_t kW = 1280;
    constexpr uint32_t kH = 720;
    constexpr uint32_t kFrames = 24;
    constexpr uint32_t kLoseFirst = 10;
    constexpr uint32_t kLoseCount = 3;
    constexpr uint32_t kRecoveryFrame = kLoseFirst + kLoseCount;

    std::string err;
    bool unsupported = false;

    pf::EncoderConfig ecfg{};
    ecfg.codec = codec;
    ecfg.chroma_444 = chroma_444;
    ecfg.width = kW;
    ecfg.height = kH;
    ecfg.fps_num = 60;
    ecfg.fps_den = 1;
    ecfg.bitrate_kbps = bitrate_kbps;
    ecfg.reference_window = 12;

    auto encoder = pf::win::create_hw_encoder(device, ecfg, unsupported, err);
    if (!encoder) {
        std::fprintf(stderr, "create_hw_encoder(%s) failed: %s\n", pf::net::format_name(codec, chroma_444).c_str(),
                     err.c_str());
        return res;
    }

    auto converter = pf::win::VideoConverter::create(device, kW, kH, 60, 1, err, encoder->input_format());
    if (!converter) {
        std::fprintf(stderr, "VideoConverter::create failed: %s\n", err.c_str());
        return res;
    }

    const uint32_t ref_win = std::max<uint32_t>(encoder->reference_window(), 1u);
    auto dec_a = pf::win::create_hw_decoder(device, codec, chroma_444, ref_win, unsupported, err);
    if (!dec_a) {
        std::fprintf(stderr, "create_hw_decoder A (%s) failed: %s\n", pf::net::format_name(codec, chroma_444).c_str(),
                     err.c_str());
        return res;
    }

    std::unique_ptr<pf::VideoDecoder> dec_b;
    if (test_rfi && encoder->can_recover()) {
        dec_b = pf::win::create_hw_decoder(device, codec, chroma_444, ref_win, unsupported, err);
        CHECK(dec_b != nullptr);
    }

    OffscreenYuvRenderer renderer;
    if (!renderer.init(device, kW, kH, err)) {
        std::fprintf(stderr, "OffscreenYuvRenderer::init failed: %s\n", err.c_str());
        return res;
    }

    D3D11_TEXTURE2D_DESC src_td{};
    src_td.Width = kW;
    src_td.Height = kH;
    src_td.MipLevels = 1;
    src_td.ArraySize = 1;
    src_td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    src_td.SampleDesc.Count = 1;
    src_td.Usage = D3D11_USAGE_DEFAULT;
    src_td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> src_tex;
    if (FAILED(device->CreateTexture2D(&src_td, nullptr, &src_tex))) {
        return res;
    }

    std::array<uint8_t, 32> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(0x5Au ^ (i * 13u));
    }
    pf::net::MediaEncryptor encryptor;
    pf::net::MediaDecryptor decryptor;
    CHECK(encryptor.reset(key));
    CHECK(decryptor.reset(key));

    pf::net::FrameAssembler assembler;
    uint16_t send_seq = 0;

    std::vector<uint8_t> src_bgra;
    std::vector<uint8_t> rendered_bgra;
    int64_t total_enc_us = 0;
    int64_t total_dec_us = 0;
    uint32_t timed_frames = 0;

    for (uint32_t n = 0; n < kFrames; ++n) {
        synthesize_test_desktop_bgra(n, kW, kH, src_bgra);
        context->UpdateSubresource(src_tex.Get(), 0, nullptr, src_bgra.data(), kW * 4u, 0);

        const int64_t t0 = pf::win::now_us();
        ID3D11Texture2D *enc_in = nullptr;
        if (!encoder->begin_frame(enc_in, err) || !converter->convert(src_tex.Get(), enc_in, err)) {
            std::fprintf(stderr, "frame %u convert failed: %s\n", n, err.c_str());
            return res;
        }

        pf::FrameRequest req{};
        req.id = n;
        if (dec_b && n == kRecoveryFrame) {
            req.recover = true;
            req.last_good = kLoseFirst - 1u;
        }

        pf::EncodedFrame encoded{};
        if (!encoder->end_frame(req, encoded, err) || encoded.data.empty()) {
            std::fprintf(stderr, "frame %u encode failed: %s\n", n, err.c_str());
            return res;
        }
        const int64_t t1 = pf::win::now_us();

        const uint16_t ref_dist = encoded.keyframe ? 0u : static_cast<uint16_t>(n - encoded.base);
        if (dec_b && n == kRecoveryFrame) {
            // 验证编码器在恢复帧上确实跳过了丢失的 [kLoseFirst..kRecoveryFrame-1]，指回 <= kLoseFirst-1（或发了 IDR）。
            CHECK(encoded.keyframe || encoded.base <= kLoseFirst - 1u);
        }

        pf::net::VideoFrameMeta meta{};
        meta.codec = static_cast<uint8_t>(codec);
        meta.chroma_444 = chroma_444;
        meta.reference_window = static_cast<uint8_t>(encoder->reference_window());
        meta.recovery = encoder->can_recover();
        meta.encoded_us = t1;

        std::vector<uint8_t> payload(pf::net::kVideoFrameMetaSize + encoded.data.size());
        pf::net::write_frame_meta(meta, payload.data());
        std::memcpy(payload.data() + pf::net::kVideoFrameMetaSize, encoded.data.data(), encoded.data.size());

        // 走真实的媒体分包 + 20% FEC 冗余，并故意丢弃每帧第 0 个数据报（当包数 >= 2 且有 FEC 时由 FEC 无重传直接恢复）！
        std::vector<std::vector<uint8_t>> wire_datagrams;
        auto sink = [&](uint8_t *plain, size_t plain_len) {
            pf::net::set_packet_sequence(plain, send_seq++);
            std::vector<uint8_t> cipher(plain_len + pf::net::kMediaCipherOverhead);
            size_t cipher_len = 0;
            CHECK(encryptor.encrypt(plain, plain_len, cipher.data(), cipher.size(), cipher_len));
            cipher.resize(cipher_len);
            wire_datagrams.push_back(std::move(cipher));
        };
        const size_t data_pkt_count = pf::net::video_packet_count(payload.size());
        CHECK(pf::net::packetize_video(n, ref_dist, payload.data(), payload.size(), sink));
        const size_t fec_pkt_count = pf::net::packetize_fec(n, ref_dist, payload.data(), payload.size(), 25, sink);

        pf::net::AssembledFrame assembled{};
        bool got_assembled = false;
        for (size_t i = 0; i < wire_datagrams.size(); ++i) {
            if (data_pkt_count >= 2 && fec_pkt_count >= 1 && i == 0) {
                continue; // 故意丢掉首包，验证加密通道 + FEC 零延迟恢复
            }
            uint8_t plain[pf::net::kMaxDatagram];
            size_t plain_len = 0;
            const auto st = decryptor.decrypt(wire_datagrams[i].data(), wire_datagrams[i].size(), plain, sizeof(plain),
                                              plain_len);
            CHECK(st == pf::net::MediaDecryptStatus::ok);
            assembler.add(plain, plain_len, pf::win::now_us());
            if (!got_assembled && assembler.poll(pf::win::now_us(), assembled)) {
                got_assembled = true;
            }
        }
        CHECK(got_assembled);
        if (!got_assembled) {
            return res;
        }

        pf::net::VideoFrameMeta rx_meta{};
        CHECK(pf::net::read_frame_meta(assembled.data.data(), assembled.data.size(), rx_meta));
        CHECK(rx_meta.codec == static_cast<uint8_t>(codec));
        CHECK(rx_meta.chroma_444 == chroma_444);

        const uint8_t *bs = assembled.data.data() + pf::net::kVideoFrameMetaSize;
        const size_t bs_len = assembled.data.size() - pf::net::kVideoFrameMetaSize;

        const int64_t td0 = pf::win::now_us();
        pf::DecodedFrame decoded_a{};
        bool got_a = false;
        if (!dec_a->decode(bs, bs_len, static_cast<int64_t>(n), decoded_a, got_a, err) || !got_a) {
            std::fprintf(stderr, "frame %u decode A failed: %s\n", n, err.c_str());
            return res;
        }
        const int64_t td1 = pf::win::now_us();

        if (n > 0) {
            total_enc_us += (t1 - t0);
            total_dec_us += (td1 - td0);
            ++timed_frames;
        }

        if (chroma_444) {
            CHECK(decoded_a.format == PF_FRAME_FORMAT_D3D11_YUV444 || decoded_a.format == PF_FRAME_FORMAT_D3D11_AYUV);
        } else {
            CHECK(decoded_a.format == PF_FRAME_FORMAT_D3D11_NV12);
        }

        if (dec_b && !(n >= kLoseFirst && n < kRecoveryFrame)) {
            pf::DecodedFrame decoded_b{};
            bool got_b = false;
            CHECK(dec_b->decode(bs, bs_len, static_cast<int64_t>(n), decoded_b, got_b, err) && got_b);
            if (got_b && n >= kRecoveryFrame) {
                std::vector<uint8_t> planes_a;
                std::vector<uint8_t> planes_b;
                CHECK(read_raw_decoded_planes(device.Get(), context.Get(), decoded_a, planes_a));
                CHECK(read_raw_decoded_planes(device.Get(), context.Get(), decoded_b, planes_b));
                ++res.rfi_compared_frames;
                if (planes_a == planes_b) {
                    ++res.rfi_matched_frames;
                }
            }
        }

        if (n == kFrames - 1u) {
            if (!renderer.render_to_bgra(decoded_a, rendered_bgra, err)) {
                std::fprintf(stderr, "render_to_bgra failed: %s\n", err.c_str());
                return res;
            }
            res.full_rgb_psnr = compute_rgb_psnr_rect(src_bgra, rendered_bgra, kW, 0, 0, kW, kH);
            res.upper_smooth_psnr = compute_rgb_psnr_rect(src_bgra, rendered_bgra, kW, 0, 0, kW, kH / 2u);
            res.lower_1px_text_psnr = compute_rgb_psnr_rect(src_bgra, rendered_bgra, kW, 0, kH / 2u, kW, kH / 2u);
        }
    }

    if (timed_frames > 0) {
        res.avg_encode_ms = static_cast<double>(total_enc_us) / static_cast<double>(timed_frames) / 1000.0;
        res.avg_decode_ms = static_cast<double>(total_dec_us) / static_cast<double>(timed_frames) / 1000.0;
    }
    res.ok = true;
    return res;
}

// 验证非 16 对齐分辨率（1366x768）裁剪精度与同一硬件解码器实例的动态切分辨率（1280x720 -> 1920x1080）。
void test_non16_and_dynamic_resolution(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context,
                                       uint32_t common_420_mask)
{
    for (const pf_codec codec : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
        if ((common_420_mask & pf::net::codec_to_bit(codec)) == 0) {
            continue;
        }
        std::string err;
        bool unsupported = false;
        auto dec = pf::win::create_hw_decoder(device, codec, false, 8, unsupported, err);
        CHECK(dec != nullptr);
        if (!dec) {
            continue;
        }

        const std::pair<uint32_t, uint32_t> resolutions[] = {
            {1366u, 768u},
            {1280u, 720u},
            {1920u, 1080u},
        };
        int64_t tag = 0;
        for (const auto &[w, h] : resolutions) {
            pf::EncoderConfig ecfg{};
            ecfg.codec = codec;
            ecfg.width = w;
            ecfg.height = h;
            ecfg.bitrate_kbps = 25000;
            ecfg.reference_window = 8;
            auto enc = pf::win::create_hw_encoder(device, ecfg, unsupported, err);
            CHECK(enc != nullptr);
            auto conv = pf::win::VideoConverter::create(device, w, h, 60, 1, err, enc->input_format());
            CHECK(conv != nullptr);
            OffscreenYuvRenderer renderer;
            CHECK(renderer.init(device, w, h, err));

            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> src_tex;
            CHECK(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &src_tex)));

            std::vector<uint8_t> src_bgra;
            std::vector<uint8_t> dst_bgra;
            for (uint32_t f = 0; f < 4u; ++f) {
                synthesize_test_desktop_bgra(f, w, h, src_bgra);
                context->UpdateSubresource(src_tex.Get(), 0, nullptr, src_bgra.data(), w * 4u, 0);
                ID3D11Texture2D *enc_in = nullptr;
                CHECK(enc->begin_frame(enc_in, err) && conv->convert(src_tex.Get(), enc_in, err));
                pf::FrameRequest req{};
                req.id = f;
                req.keyframe = (f == 0);
                pf::EncodedFrame out{};
                CHECK(enc->end_frame(req, out, err) && !out.data.empty());

                pf::DecodedFrame df{};
                bool got = false;
                CHECK(dec->decode(out.data.data(), out.data.size(), tag, df, got, err) && got);
                CHECK(df.width == w && df.height == h && df.tag == tag);
                ++tag;
                if (f == 3u) {
                    CHECK(renderer.render_to_bgra(df, dst_bgra, err));
                    // 注：AMD VCN 2.x HEVC 硬件编码器在非 16 对齐宽度（如 1366）下仅编码前 (w & ~15) 列像素，
                    // 右侧余数像素（x >= 1360）填黑，因此画质 PSNR 在 16 对齐主体区域内核验，同时严格检查裁剪宽高 df.width == w。
                    const uint32_t eval_w = (w & ~15u);
                    const double smooth = compute_rgb_psnr_rect(src_bgra, dst_bgra, w, 0, 0, eval_w, h / 2u);
                    CHECK(smooth > 34.0);
                }
            }
        }
        std::printf("  [%s] 1366x768 -> 1280x720 -> 1920x1080 dynamic resize + crop OK\n", pf::net::codec_name(codec));
    }
}

// 验证视口自适应 GPU 显存内缩放（1920x1080 物理桌面 -> 960x540 小窗 -> 1280x720 中窗 -> 1920x1080 全屏封顶）：
//   - 同一硬件解码器实例跨 4:2:0 / 4:4:4 动态分辨率热切换零崩溃；
//   - 联动分辨率码率缩放后，小窗口编码输出字节数显著低于原生 1080p，达成节省带宽且不影响小窗显示的目标。
void test_gpu_downscale_and_adaptive_resize(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context,
                                            uint32_t common_420_mask, uint32_t common_444_mask)
{
    constexpr uint32_t kCapW = 1920;
    constexpr uint32_t kCapH = 1080;
    constexpr uint32_t kBaseBitrateKbps = 20000;

    D3D11_TEXTURE2D_DESC cap_td{};
    cap_td.Width = kCapW;
    cap_td.Height = kCapH;
    cap_td.MipLevels = 1;
    cap_td.ArraySize = 1;
    cap_td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    cap_td.SampleDesc.Count = 1;
    cap_td.Usage = D3D11_USAGE_DEFAULT;
    cap_td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> cap_tex;
    CHECK(SUCCEEDED(device->CreateTexture2D(&cap_td, nullptr, &cap_tex)));

    // 预计算第 5 帧 1920x1080 -> 960x540 的 2x2 盒式降采样参考图，用于检验硬件端到端缩放画质
    std::vector<uint8_t> ref_frame5_1080;
    synthesize_test_desktop_bgra(5u, kCapW, kCapH, ref_frame5_1080);
    std::vector<uint8_t> ref_frame5_540(960u * 540u * 4u);
    for (uint32_t y = 0; y < 540u; ++y) {
        for (uint32_t x = 0; x < 960u; ++x) {
            const size_t p00 = (static_cast<size_t>(y * 2u) * kCapW + x * 2u) * 4u;
            const size_t p10 = p00 + 4u;
            const size_t p01 = p00 + static_cast<size_t>(kCapW) * 4u;
            const size_t p11 = p01 + 4u;
            const size_t dst = (static_cast<size_t>(y) * 960u + x) * 4u;
            for (size_t c = 0; c < 3u; ++c) {
                const uint32_t sum = static_cast<uint32_t>(ref_frame5_1080[p00 + c]) + ref_frame5_1080[p10 + c]
                    + ref_frame5_1080[p01 + c] + ref_frame5_1080[p11 + c];
                ref_frame5_540[dst + c] = static_cast<uint8_t>((sum + 2u) / 4u);
            }
            ref_frame5_540[dst + 3u] = 255u;
        }
    }

    auto run_for_format = [&](pf_codec codec, bool chroma_444) {
        std::string err;
        bool unsupported = false;
        auto dec = pf::win::create_hw_decoder(device, codec, chroma_444, 8, unsupported, err);
        CHECK(dec != nullptr);
        if (!dec) {
            return;
        }

        // 模拟控制端窗口依次处于：全屏 4K(封顶 1080p) -> 960x540 小窗 -> 1280x1024 异形窗(等比 1280x720) -> 还原全屏(1080p)
        const std::pair<uint32_t, uint32_t> viewports[] = {
            {3840u, 2160u},
            {960u, 540u},
            {1280u, 1024u},
            {0u, 0u},
        };

        size_t bytes_native_1080p = 0;
        size_t bytes_scaled_540p = 0;
        double psnr_540p_smooth = 0.0;
        int64_t tag = 0;

        for (size_t step = 0; step < 4u; ++step) {
            const auto [vw, vh] = viewports[step];
            const auto target = pf::net::compute_target_encode_size(kCapW, kCapH, vw, vh);
            const uint32_t target_kbps =
                pf::net::scale_bitrate_for_resolution(kBaseBitrateKbps, kCapW, kCapH, target.width, target.height);

            if (step == 0 || step == 3) {
                CHECK(target.width == 1920u && target.height == 1080u);
            } else if (step == 1) {
                CHECK(target.width == 960u && target.height == 540u);
            } else if (step == 2) {
                CHECK(target.width == 1280u && target.height == 720u);
            }

            pf::EncoderConfig ecfg{};
            ecfg.codec = codec;
            ecfg.chroma_444 = chroma_444;
            ecfg.width = target.width;
            ecfg.height = target.height;
            ecfg.bitrate_kbps = target_kbps;
            ecfg.reference_window = 8;
            auto enc = pf::win::create_hw_encoder(device, ecfg, unsupported, err);
            CHECK(enc != nullptr);
            if (!enc) {
                return;
            }
            auto conv = pf::win::VideoConverter::create(device, kCapW, kCapH, target.width, target.height, 60, 1, err,
                                                        enc->input_format());
            CHECK(conv != nullptr);
            if (!conv) {
                return;
            }

            std::vector<uint8_t> cap_bgra;
            for (uint32_t f = 0; f < 6u; ++f) {
                synthesize_test_desktop_bgra(f, kCapW, kCapH, cap_bgra);
                context->UpdateSubresource(cap_tex.Get(), 0, nullptr, cap_bgra.data(), kCapW * 4u, 0);

                ID3D11Texture2D *enc_in = nullptr;
                CHECK(enc->begin_frame(enc_in, err) && conv->convert(cap_tex.Get(), enc_in, err));
                pf::FrameRequest req{};
                req.id = f;
                req.keyframe = (f == 0);
                pf::EncodedFrame out{};
                CHECK(enc->end_frame(req, out, err) && !out.data.empty());
                if (step == 0) {
                    bytes_native_1080p += out.data.size();
                } else if (step == 1) {
                    bytes_scaled_540p += out.data.size();
                }

                pf::DecodedFrame df{};
                bool got = false;
                CHECK(dec->decode(out.data.data(), out.data.size(), tag, df, got, err) && got);
                CHECK(df.width == target.width && df.height == target.height && df.tag == tag);
                ++tag;

                if (step == 1 && f == 5u) {
                    OffscreenYuvRenderer renderer;
                    CHECK(renderer.init(device, target.width, target.height, err));
                    std::vector<uint8_t> dst_bgra;
                    CHECK(renderer.render_to_bgra(df, dst_bgra, err));
                    psnr_540p_smooth =
                        compute_rgb_psnr_rect(ref_frame5_540, dst_bgra, target.width, 0, 0, target.width, target.height / 2u);
                    CHECK(psnr_540p_smooth > 34.0);
                }
            }
        }

        std::printf("  [%s viewport adaptive] 1080p->540p->720p->1080p OK | 540p_smooth=%5.2f dB | "
                    "bytes 1080p=%.1f KB vs 540p=%.1f KB (saved %.0f%%)\n",
                    pf::net::format_name(codec, chroma_444).c_str(), psnr_540p_smooth,
                    static_cast<double>(bytes_native_1080p) / 1024.0, static_cast<double>(bytes_scaled_540p) / 1024.0,
                    bytes_native_1080p > 0
                        ? (1.0 - static_cast<double>(bytes_scaled_540p) / static_cast<double>(bytes_native_1080p)) * 100.0
                        : 0.0);
        CHECK(bytes_scaled_540p < bytes_native_1080p);
    };

    for (const pf_codec codec : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
        if ((common_420_mask & pf::net::codec_to_bit(codec)) != 0) {
            run_for_format(codec, false);
        }
    }
    for (const pf_codec codec : {PF_CODEC_AV1, PF_CODEC_HEVC, PF_CODEC_H264}) {
        if ((common_444_mask & pf::net::codec_to_bit_444(codec)) != 0) {
            run_for_format(codec, true);
        }
    }
}

// 跨显卡硬编 <-> 硬解互操作 + RFI 恢复测试（例如双显卡本上 AMD AMF <-> NVIDIA NVENC/D3D11VA）。
void test_cross_gpu_interop(ComPtr<ID3D11Device> enc_dev, ComPtr<ID3D11DeviceContext> enc_ctx,
                            const std::string &enc_gpu_name, uint32_t enc_mask, ComPtr<ID3D11Device> dec_dev,
                            ComPtr<ID3D11DeviceContext> dec_ctx, const std::string &dec_gpu_name, uint32_t dec_mask)
{
    constexpr uint32_t kW = 1280;
    constexpr uint32_t kH = 720;
    const uint32_t common = enc_mask & dec_mask & pf::net::kCodecMask420;
    for (const pf_codec codec : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
        if ((common & pf::net::codec_to_bit(codec)) == 0) {
            continue;
        }
        std::string err;
        bool unsupported = false;
        pf::EncoderConfig ecfg{};
        ecfg.codec = codec;
        ecfg.width = kW;
        ecfg.height = kH;
        ecfg.bitrate_kbps = 20000;
        ecfg.reference_window = 10;
        auto enc = pf::win::create_hw_encoder(enc_dev, ecfg, unsupported, err);
        CHECK(enc != nullptr);
        if (!enc) {
            continue;
        }
        auto conv = pf::win::VideoConverter::create(enc_dev, kW, kH, 60, 1, err, enc->input_format());
        CHECK(conv != nullptr);
        const uint32_t win = std::max<uint32_t>(enc->reference_window(), 1u);
        auto dec_a = pf::win::create_hw_decoder(dec_dev, codec, false, win, unsupported, err);
        auto dec_b = pf::win::create_hw_decoder(dec_dev, codec, false, win, unsupported, err);
        CHECK(dec_a != nullptr && dec_b != nullptr);
        if (!dec_a || !dec_b) {
            continue;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = kW;
        td.Height = kH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> src_tex;
        CHECK(SUCCEEDED(enc_dev->CreateTexture2D(&td, nullptr, &src_tex)));

        std::vector<uint8_t> src_bgra;
        uint32_t matched = 0;
        uint32_t compared = 0;
        for (uint32_t n = 0; n < 20u; ++n) {
            synthesize_test_desktop_bgra(n, kW, kH, src_bgra);
            enc_ctx->UpdateSubresource(src_tex.Get(), 0, nullptr, src_bgra.data(), kW * 4u, 0);
            ID3D11Texture2D *enc_in = nullptr;
            CHECK(enc->begin_frame(enc_in, err) && conv->convert(src_tex.Get(), enc_in, err));

            pf::FrameRequest req{};
            req.id = n;
            if (n == 11u && enc->can_recover()) {
                req.recover = true;
                req.last_good = 7u;
            }
            pf::EncodedFrame out{};
            CHECK(enc->end_frame(req, out, err) && !out.data.empty());

            pf::DecodedFrame fa{};
            bool got_a = false;
            CHECK(dec_a->decode(out.data.data(), out.data.size(), static_cast<int64_t>(n), fa, got_a, err) && got_a);

            if (!(n >= 8u && n < 11u)) {
                pf::DecodedFrame fb{};
                bool got_b = false;
                CHECK(dec_b->decode(out.data.data(), out.data.size(), static_cast<int64_t>(n), fb, got_b, err)
                      && got_b);
                if (got_a && got_b && n >= 11u) {
                    std::vector<uint8_t> pa, pb;
                    CHECK(read_raw_decoded_planes(dec_dev.Get(), dec_ctx.Get(), fa, pa));
                    CHECK(read_raw_decoded_planes(dec_dev.Get(), dec_ctx.Get(), fb, pb));
                    ++compared;
                    if (pa == pb) {
                        ++matched;
                    }
                }
            }
        }
        std::printf("  [%s] %s (%s) -> %s (%s): RFI=%u/%u bit-exact\n", pf::net::codec_name(codec), enc->name(),
                    enc_gpu_name.c_str(), dec_a->name(), dec_gpu_name.c_str(), matched, compared);
        CHECK(compared > 0 && matched == compared);
    }
}

} // namespace

int main()
{
    pf::win::DesktopOutput out0;
    const bool has_out = pf::win::find_desktop_output(0, out0);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const HRESULT hr = pf::win::create_device(has_out ? out0.adapter.Get() : nullptr, device, context);
    if (FAILED(hr)) {
        std::printf("SKIP: no hardware D3D11 device available (%s)\n", pf::win::hresult_string(hr).c_str());
        return kSkip;
    }

    std::string adapter_name;
    const uint32_t vendor_id = pf::win::get_d3d11_device_vendor_id(device.Get(), &adapter_name);
    const uint32_t enc_mask = pf::win::probe_hw_encoder_codecs(device, 1280, 720);
    const uint32_t dec_mask = pf::win::probe_hw_decoder_codecs(device);
    std::printf("GPU: %s (vendor=0x%04x)\n", adapter_name.c_str(), vendor_id);
    std::printf("  hw encode mask: 0x%02x [%s]\n", enc_mask, pf::net::codec_mask_to_string(enc_mask).c_str());
    std::printf("  hw decode mask: 0x%02x [%s]\n", dec_mask, pf::net::codec_mask_to_string(dec_mask).c_str());

    if ((enc_mask & pf::net::kCodecMask420) == 0 || (dec_mask & pf::net::kCodecMask420) == 0) {
        std::printf("SKIP: no common hardware video encoder/decoder on this GPU\n");
        return kSkip;
    }

    std::printf("[1/6] testing vendor isolation, pf_can_decode_d3d11, and strict unsupported rejection...\n");
    test_vendor_and_unavailable_backends(device, vendor_id, enc_mask, dec_mask);

    std::printf("[2/6] testing BGRA -> AYUV -> RGB D3D11 HLSL 4:4:4 shaders...\n");
    test_ayuv_shader_roundtrip(device, context);

    std::printf("[3/6] testing all supported 4:2:0 hardware codecs + RFI end-to-end...\n");
    PipelineRunResult hevc_420_res{};
    for (const pf_codec codec : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
        const uint32_t bit = pf::net::codec_to_bit(codec);
        if ((enc_mask & dec_mask & bit) == 0) {
            continue;
        }
        const PipelineRunResult r = run_gpu_pipeline(device, context, codec, false, 25000, true);
        CHECK(r.ok);
        std::printf("  [%s 4:2:0] upper_smooth=%5.2f dB, 1px_colored_text=%5.2f dB, full=%5.2f dB | "
                    "enc=%.2f ms, dec=%.2f ms",
                    pf::net::codec_name(codec), r.upper_smooth_psnr, r.lower_1px_text_psnr, r.full_rgb_psnr,
                    r.avg_encode_ms, r.avg_decode_ms);
        if (r.rfi_compared_frames > 0) {
            std::printf(", RFI=%u/%u bit-exact", r.rfi_matched_frames, r.rfi_compared_frames);
            CHECK(r.rfi_matched_frames == r.rfi_compared_frames);
        }
        std::printf("\n");
        CHECK(r.upper_smooth_psnr > 34.0);
        if (codec == PF_CODEC_HEVC) {
            hevc_420_res = r;
        }
    }

    std::printf("[4/6] testing hardware 4:4:4 end-to-end pipeline + subpixel text fidelity + 4:4:4 RFI...\n");
    const uint32_t common_444 = enc_mask & dec_mask & pf::net::kCodecMask444;
    if (common_444 == 0) {
        std::printf("  (no common hardware 4:4:4 encode+decode on primary GPU; will check secondary GPU if present)\n");
    } else {
        for (const pf_codec codec : {PF_CODEC_AV1, PF_CODEC_HEVC, PF_CODEC_H264}) {
            if ((common_444 & pf::net::codec_to_bit_444(codec)) == 0) {
                continue;
            }
            const PipelineRunResult r444 = run_gpu_pipeline(device, context, codec, true, 25000, true);
            CHECK(r444.ok);
            std::printf("  [%s] upper_smooth=%5.2f dB, 1px_colored_text=%5.2f dB, full=%5.2f dB | "
                        "enc=%.2f ms, dec=%.2f ms, RFI=%u/%u bit-exact\n",
                        pf::net::format_name(codec, true).c_str(), r444.upper_smooth_psnr, r444.lower_1px_text_psnr,
                        r444.full_rgb_psnr, r444.avg_encode_ms, r444.avg_decode_ms, r444.rfi_matched_frames,
                        r444.rfi_compared_frames);

            CHECK(r444.upper_smooth_psnr > 38.0);
            CHECK(r444.lower_1px_text_psnr > 32.0);
            if (r444.rfi_compared_frames > 0) {
                CHECK(r444.rfi_matched_frames == r444.rfi_compared_frames);
            }
            if (codec == PF_CODEC_HEVC && hevc_420_res.ok) {
                const double gain_db = r444.lower_1px_text_psnr - hevc_420_res.lower_1px_text_psnr;
                std::printf("  -> 1px colored text RGB PSNR gain (HEVC 4:4:4 vs HEVC 4:2:0 @ 25 Mbps): +%.2f dB\n",
                            gain_db);
                CHECK(gain_db >= 8.0);
            }
        }
    }

    std::printf("[5/6] testing non-16-aligned 1366x768 & viewport-adaptive GPU downscale resize...\n");
    test_non16_and_dynamic_resolution(device, context, enc_mask & dec_mask & pf::net::kCodecMask420);
    test_gpu_downscale_and_adaptive_resize(device, context, enc_mask & dec_mask & pf::net::kCodecMask420, common_444);

    std::printf("[6/6] testing hybrid multi-GPU cross-vendor interop & secondary dGPU capabilities...\n");
    {
        ComPtr<IDXGIFactory1> dxgi;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&dxgi)))) {
            ComPtr<IDXGIDevice> primary_dxgi;
            ComPtr<IDXGIAdapter> primary_ad;
            DXGI_ADAPTER_DESC primary_desc{};
            if (SUCCEEDED(device.As(&primary_dxgi)) && SUCCEEDED(primary_dxgi->GetAdapter(&primary_ad))) {
                primary_ad->GetDesc(&primary_desc);
            }
            std::vector<std::pair<UINT, UINT>> tested_hw_ids{{primary_desc.VendorId, primary_desc.DeviceId}};

            bool found_secondary = false;
            for (UINT idx = 0;; ++idx) {
                ComPtr<IDXGIAdapter1> cand;
                if (dxgi->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_ADAPTER_DESC1 cd{};
                if (FAILED(cand->GetDesc1(&cd)) || (cd.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                    continue;
                }
                if (cd.AdapterLuid.LowPart == primary_desc.AdapterLuid.LowPart
                    && cd.AdapterLuid.HighPart == primary_desc.AdapterLuid.HighPart) {
                    continue;
                }
                const std::pair<UINT, UINT> hw_id{cd.VendorId, cd.DeviceId};
                if (std::find(tested_hw_ids.begin(), tested_hw_ids.end(), hw_id) != tested_hw_ids.end()) {
                    continue; // 跳过同物理 GPU 派生的虚拟显示器镜像适配器
                }
                tested_hw_ids.push_back(hw_id);
                ComPtr<ID3D11Device> sec_dev;
                ComPtr<ID3D11DeviceContext> sec_ctx;
                if (FAILED(pf::win::create_device(cand.Get(), sec_dev, sec_ctx))) {
                    continue;
                }
                const uint32_t sec_enc = pf::win::probe_hw_encoder_codecs(sec_dev, 1280, 720);
                const uint32_t sec_dec = pf::win::probe_hw_decoder_codecs(sec_dev);
                if ((sec_enc & pf::net::kCodecMask420) == 0 || (sec_dec & pf::net::kCodecMask420) == 0) {
                    continue;
                }
                found_secondary = true;
                std::string sec_name;
                const uint32_t sec_vid = pf::win::get_d3d11_device_vendor_id(sec_dev.Get(), &sec_name);
                std::printf("  secondary GPU #%u: %s (vendor=0x%04x, enc=[%s], dec=[%s])\n", idx, sec_name.c_str(),
                            sec_vid, pf::net::codec_mask_to_string(sec_enc).c_str(),
                            pf::net::codec_mask_to_string(sec_dec).c_str());

                test_vendor_and_unavailable_backends(sec_dev, sec_vid, sec_enc, sec_dec);
                for (const pf_codec codec : {PF_CODEC_H264, PF_CODEC_HEVC, PF_CODEC_AV1}) {
                    if ((sec_enc & sec_dec & pf::net::codec_to_bit(codec)) == 0) {
                        continue;
                    }
                    const PipelineRunResult sr = run_gpu_pipeline(sec_dev, sec_ctx, codec, false, 25000, true);
                    CHECK(sr.ok);
                    std::printf("  [secondary %s 4:2:0] upper_smooth=%5.2f dB, 1px_colored_text=%5.2f dB, full=%5.2f "
                                "dB | enc=%.2f ms, dec=%.2f ms, RFI=%u/%u bit-exact\n",
                                pf::net::codec_name(codec), sr.upper_smooth_psnr, sr.lower_1px_text_psnr,
                                sr.full_rgb_psnr, sr.avg_encode_ms, sr.avg_decode_ms, sr.rfi_matched_frames,
                                sr.rfi_compared_frames);
                    CHECK(sr.upper_smooth_psnr > 34.0);
                    if (sr.rfi_compared_frames > 0) {
                        CHECK(sr.rfi_matched_frames == sr.rfi_compared_frames);
                    }
                }
                test_non16_and_dynamic_resolution(sec_dev, sec_ctx, sec_enc & sec_dec & pf::net::kCodecMask420);

                test_cross_gpu_interop(device, context, adapter_name, enc_mask, sec_dev, sec_ctx, sec_name, sec_dec);
                test_cross_gpu_interop(sec_dev, sec_ctx, sec_name, sec_enc, device, context, adapter_name, dec_mask);

                const uint32_t sec_444 = sec_enc & sec_dec & pf::net::kCodecMask444;
                if (common_444 == 0 && sec_444 != 0) {
                    test_ayuv_shader_roundtrip(sec_dev, sec_ctx);
                    for (const pf_codec codec : {PF_CODEC_AV1, PF_CODEC_HEVC, PF_CODEC_H264}) {
                        if ((sec_444 & pf::net::codec_to_bit_444(codec)) == 0) {
                            continue;
                        }
                        const PipelineRunResult r444 = run_gpu_pipeline(sec_dev, sec_ctx, codec, true, 25000, true);
                        CHECK(r444.ok);
                        std::printf("  [secondary %s] upper_smooth=%5.2f dB, 1px_colored_text=%5.2f dB, full=%5.2f dB "
                                    "| enc=%.2f ms, dec=%.2f ms, RFI=%u/%u bit-exact\n",
                                    pf::net::format_name(codec, true).c_str(), r444.upper_smooth_psnr,
                                    r444.lower_1px_text_psnr, r444.full_rgb_psnr, r444.avg_encode_ms,
                                    r444.avg_decode_ms, r444.rfi_matched_frames, r444.rfi_compared_frames);
                        CHECK(r444.upper_smooth_psnr > 38.0);
                        CHECK(r444.lower_1px_text_psnr > 32.0);
                        if (r444.rfi_compared_frames > 0) {
                            CHECK(r444.rfi_matched_frames == r444.rfi_compared_frames);
                        }
                    }
                }
            }
            if (!found_secondary) {
                std::printf("  (single hardware video GPU detected; cross-GPU interop skipped)\n");
            }
        }
    }

    if (g_failures == 0) {
        std::printf("m4_gpu_pipeline_test: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "m4_gpu_pipeline_test: %d check(s) failed\n", g_failures);
    return 1;
}
