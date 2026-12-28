// 主机端 GPU 显存内色彩转换与等比缩放（全程不经过系统内存）：
//   - 4:2:0（默认 target_format = DXGI_FORMAT_NV12）：走 D3D11 Video Processor，一次性完成硬件缩放 + BT.709 limited range NV12 输出。
//   - 4:4:4（target_format = DXGI_FORMAT_AYUV）：走预编译 D3D11 HLSL 像素着色器（1:1 直读或面积积分高质量降采样），输出 BT.709 limited range AYUV。
#pragma once

#include "d3d11_util.h"

#include <map>
#include <memory>
#include <string>

namespace pf::win {

class VideoConverter {
public:
    // 1:1 同尺寸色彩空间转换便捷重载。
    static std::unique_ptr<VideoConverter> create(ComPtr<ID3D11Device> device, uint32_t width, uint32_t height,
                                                  uint32_t fps_num, uint32_t fps_den, std::string &error,
                                                  DXGI_FORMAT target_format = DXGI_FORMAT_NV12)
    {
        return create(std::move(device), width, height, width, height, fps_num, fps_den, error, target_format);
    }

    // src_width / src_height 为采集源画面有效尺寸；dst_width / dst_height 为编码目标画面有效尺寸。
    // 目标纹理可以比 dst 更大（编码器按偶数或 16 对齐），只写它左上角 dst_width x dst_height 区域。
    static std::unique_ptr<VideoConverter> create(ComPtr<ID3D11Device> device, uint32_t src_width, uint32_t src_height,
                                                  uint32_t dst_width, uint32_t dst_height, uint32_t fps_num,
                                                  uint32_t fps_den, std::string &error,
                                                  DXGI_FORMAT target_format = DXGI_FORMAT_NV12);

    // source：BGRA（DXGI_FORMAT_B8G8R8A8_UNORM）。target：target_format（NV12 或 AYUV）。两者建在同一个 D3D11 设备上。
    // cache_output_view：仅对固定纹理池为 true；当编码器走临时 AllocSurface 回退路径时传 false，避免视图缓存钉死临时显存纹理。
    bool convert(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error, bool cache_output_view = true);

    DXGI_FORMAT target_format() const { return target_format_; }
    uint32_t src_width() const { return src_width_; }
    uint32_t src_height() const { return src_height_; }
    uint32_t dst_width() const { return dst_width_; }
    uint32_t dst_height() const { return dst_height_; }

private:
    VideoConverter() = default;
    bool init_nv12_processor(uint32_t fps_num, uint32_t fps_den, std::string &error);
    bool init_ayuv_shader(std::string &error);
    bool convert_nv12(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error, bool cache_output_view);
    bool convert_ayuv(ID3D11Texture2D *source, ID3D11Texture2D *target, std::string &error, bool cache_output_view);
    ID3D11VideoProcessorOutputView *output_view_for(ID3D11Texture2D *target, bool cache,
                                                    ComPtr<ID3D11VideoProcessorOutputView> &ephemeral);
    ID3D11RenderTargetView *ayuv_rtv_for(ID3D11Texture2D *target, bool cache,
                                         ComPtr<ID3D11RenderTargetView> &ephemeral);
    bool ensure_texture(ComPtr<ID3D11Texture2D> &texture, const D3D11_TEXTURE2D_DESC &like, UINT bind_flags);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    DXGI_FORMAT target_format_ = DXGI_FORMAT_NV12;
    uint32_t src_width_ = 0;
    uint32_t src_height_ = 0;
    uint32_t dst_width_ = 0;
    uint32_t dst_height_ = 0;

    // 4:2:0 Video Processor 路径
    ComPtr<ID3D11VideoDevice> video_device_;
    ComPtr<ID3D11VideoContext> video_context_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;

    // 4:4:4 HLSL 着色器路径
    ComPtr<ID3D11VertexShader> ayuv_vs_;
    ComPtr<ID3D11PixelShader> ayuv_ps_;
    ComPtr<ID3D11Buffer> ayuv_cb_;

    // 能直接在伙伴的纹理上建视图就直接用（零拷贝）；驱动不让的话，中间垫一张自己的纹理再做一次显存内拷贝。
    bool copy_source_ = false;
    bool copy_target_ = false;
    bool path_logged_ = false;
    ComPtr<ID3D11Texture2D> source_copy_;
    ComPtr<ID3D11Texture2D> target_copy_;
    std::map<ID3D11Texture2D *, ComPtr<ID3D11VideoProcessorOutputView>> output_views_;
    std::map<ID3D11Texture2D *, ComPtr<ID3D11RenderTargetView>> ayuv_rtvs_;
};

} // namespace pf::win
