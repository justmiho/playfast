// 会话窗口的 D3D11 上屏：flip-model swapchain + 把 NV12 (4:2:0) / YUV444 / AYUV (4:4:4) 转成 RGB 的着色器。
// 解码器和这里共用同一个 D3D11 设备，解出来的显存纹理直接采样，不经过内存。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif

#include <d3d11.h>
#include <dxgi1_5.h>
#include <windows.h>
#include <wingdi.h>
#include <wrl/client.h>

#include "playfast/core.h"

#include <string>
#include <vector>

class D3D11Renderer {
public:
    bool init(HWND hwnd, std::string &error, pf_codec preferred_codec = static_cast<pf_codec>(0),
              pf_chroma preferred_chroma = PF_CHROMA_420);

    // 交给 pf_session_config.d3d11_device。
    ID3D11Device *device() const { return device_.Get(); }
    uint32_t back_width() const { return back_width_; }
    uint32_t back_height() const { return back_height_; }

    // 换成新的一帧。会持有纹理的引用，之后重画（比如窗口改了大小）还用它。
    bool set_frame(const pf_frame &frame, std::string &error);
    // 立即释放当前持有的解码帧纹理与 SRV 缓存（切屏/重建解码器前调用，消除 2x 显存峰值）。
    void clear_frame();
    bool has_frame() const { return luma_view_ != nullptr; }

    // 把当前帧等比缩放、居中画到窗口里并 present。窗口尺寸变了会自动调整 swapchain。
    bool render(std::string &error);

    // 调试用：把当前帧按窗口里的样子重画一遍，回读后存成 BMP。
    // 会话窗口把自己排除在屏幕采集之外，截图工具截不到它，要看它画了什么只能这样。
    bool save_bmp(const char *path, std::string &error);

    // 窗口里的像素坐标 -> 远程画面的像素坐标。落在黑边上时返回 false。
    bool window_to_frame(float window_x, float window_y, float &frame_x, float &frame_y) const;

private:
    bool resize_if_needed(std::string &error);
    void update_viewport();
    void draw();

    template <typename T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    HWND hwnd_ = nullptr;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapchain_;
    ComPtr<ID3D11RenderTargetView> target_view_;
    ComPtr<ID3D11VertexShader> vertex_shader_;
    ComPtr<ID3D11PixelShader> ps_nv12_;
    ComPtr<ID3D11PixelShader> ps_yuv444_;
    ComPtr<ID3D11PixelShader> ps_ayuv_;
    ID3D11PixelShader *active_ps_ = nullptr;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> params_;
    bool allow_tearing_ = false;
    UINT back_width_ = 0;
    UINT back_height_ = 0;

    struct CachedSrvEntry {
        ID3D11Texture2D *texture = nullptr;
        UINT array_index = 0;
        pf_frame_format format = PF_FRAME_FORMAT_D3D11_NV12;
        ComPtr<ID3D11ShaderResourceView> luma;
        ComPtr<ID3D11ShaderResourceView> chroma;
    };

    ComPtr<ID3D11Texture2D> frame_texture_;
    ComPtr<ID3D11ShaderResourceView> luma_view_;
    ComPtr<ID3D11ShaderResourceView> chroma_view_;
    // 按 (texture, array_index, format) 缓存 SRV，避免 60-144 fps 下每帧重建 SRV；
    // 一旦检测到纹理尺寸/格式/数组池变化立即清空，确保绝不通过 SRV 钉死已淘汰解码器的纹理池。
    std::vector<CachedSrvEntry> srv_cache_;
    ID3D11Texture2D *cached_array_texture_ = nullptr;
    UINT cached_tex_width_ = 0;
    UINT cached_tex_height_ = 0;
    UINT cached_tex_array_size_ = 0;
    DXGI_FORMAT cached_tex_dxgi_format_ = DXGI_FORMAT_UNKNOWN;
    uint32_t frame_width_ = 0;
    uint32_t frame_height_ = 0;
    D3D11_VIEWPORT viewport_{};
};
