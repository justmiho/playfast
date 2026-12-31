// DXGI Desktop Duplication 采集：拿到的是显存里的 BGRA 纹理，不回读到内存；
// 同时从同一份 DXGI_OUTDUPL_FRAME_INFO 顺手抽取远端硬件光标的形状、热点与可见性（支持纯光标变更帧）。
#pragma once

#include "../net/cursor_shape.h"
#include "d3d11_util.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pf::win {

struct CapturedFrame {
    // 桌面图像。只在下一次 acquire() / release_frame() 之前有效，要留着用就得先拷走。
    ComPtr<ID3D11Texture2D> texture;
    // 系统把这一帧合成出来的时间（微秒，now_us() 的时基）。
    int64_t present_time_us = 0;
    // 距上一次拿到的帧，系统又合成了几帧。大于 1 说明我们取得比桌面刷新慢，中间丢了帧。
    uint32_t accumulated_frames = 0;
    // 本次 acquire 期间远端光标形状或可见性发生了变化（可从 DxgiCapture::cursor() 读取最新快照）。
    bool cursor_changed = false;
};

class DxgiCapture {
public:
    enum class Status {
        frame,       // 拿到了新画面（可能同时附带 cursor_changed）
        cursor_only, // 桌面图像未变，但远端光标形状或可见性刚发生了变化
        timeout,     // 这段时间里桌面图像与光标状态均无实质变化
        error,       // 出错且恢复不了；看 last_error()
    };

    // device 必须建在 output 所属的适配器上。
    // follow_input_desktop 为 true 时（SYSTEM 服务模式），在打开/重建 duplication 前同步线程到当前活动输入桌面。
    static std::unique_ptr<DxgiCapture> create(ComPtr<ID3D11Device> device, const DesktopOutput &output,
                                               std::string &error, bool follow_input_desktop = false);

    // 等最多 timeout_ms 毫秒取下一帧或光标变更。会先释放上一帧。
    // 分辨率变化、切换桌面（UAC、锁屏）时 duplication 会失效，这里自动重建；
    // 重建期间返回 timeout，尺寸可能跟着变，调用方要每帧看 width() / height()。
    Status acquire(uint32_t timeout_ms, CapturedFrame &frame);
    void release_frame();

    // 丢掉当前的 duplication，下一次 acquire() 时重建。重建后的第一帧一定是完整的桌面，
    // 所以屏幕静止时想"再要一张当前画面"（新的控制端连上来、对面要关键帧）就调它。
    void restart();

    // 主动采样一次操作系统光标可见性与相对模式状态（新客户端刚连入或切屏时可零延迟同步光标状态）。
    bool poll_cursor_state();

    // 跨显示器热切换时保留最近一次有效的非透明光标位图缓存，避免光标形状未变时新输出尚未推送位图。
    bool export_cached_shape(net::NormalizedCursor &out) const;
    void seed_shape_cache(const net::NormalizedCursor &shape);

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    DXGI_FORMAT format() const { return format_; }
    const RECT &output_rect() const { return output_rect_; }
    const std::string &output_name() const { return output_name_; }
    bool has_cursor() const { return has_cursor_; }
    const net::NormalizedCursor &cursor() const { return cursor_; }
    const std::string &last_error() const { return last_error_; }
    bool desktop_inaccessible() const { return desktop_inaccessible_; }

private:
    DxgiCapture() = default;
    HRESULT open();
    bool extract_pointer(const DXGI_OUTDUPL_FRAME_INFO &info);
    bool refresh_cursor_state(bool force_os_poll);

    ComPtr<ID3D11Device> device_;
    ComPtr<IDXGIOutput1> output_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    RECT output_rect_{};
    std::string output_name_; // fresh DXGI descriptor, never the startup fallback
    bool frame_held_ = false;
    bool first_frame_ = true;
    bool follow_input_desktop_ = false;
    bool desktop_inaccessible_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool has_cursor_ = false;
    net::NormalizedCursor cursor_{};
    net::NormalizedCursor shape_cache_{};
    bool dxgi_shape_transparent_ = false;
    bool dxgi_has_visible_ = false;
    bool dxgi_visible_ = true;
    bool os_cursor_known_ = false;
    bool os_cursor_showing_ = true;
    bool os_cursor_hcursor_null_ = false;
    bool os_cursor_in_output_ = true;
    POINT os_cursor_pos_{};
    int64_t last_os_cursor_poll_us_ = 0;
    std::vector<uint8_t> pointer_shape_buf_;
    std::string last_error_;
};

} // namespace pf::win
