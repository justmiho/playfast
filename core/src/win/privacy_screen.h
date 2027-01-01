// Windows 被控端 100% 纯黑物理隐私屏（基于 WDA_EXCLUDEFROMCAPTURE + 点击穿透全屏最高置顶黑幕）。
//
// 原理与安全边界：
//   - 仅在 Windows 10 2004（Build 19041）及以上系统启用：早期版本 WDA_EXCLUDEFROMCAPTURE 会把采集端也涂黑，
//     而 Build 19041+ 上 DWM 会在喂给 IDXGIOutputDuplication 时自动剔除该窗口，实现“物理显示器 100% 纯黑息屏感，
//     远端画面与鼠标点击穿透 100% 正常”。
//   - 窗口在 ShowWindow 之前先完成 SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) 校验（失败则立即放弃，绝不致盲远控端）。
//   - 三重防锁死安全阀：
//       1) 会话断开 / 心跳超时 / Host 析构立即销毁全部黑幕窗口并同步 join 线程；
//       2) 被控端本地物理紧急快捷键（Raw Input 硬件级识别 Ctrl+Alt+P）随时强制解除；
//       3) 窗口归属宿主进程自身，哪怕进程异常崩溃被强杀，OS 内核也会立即回收全部 HWND。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace pf::win {

class PrivacyScreen {
public:
    PrivacyScreen() = default;
    ~PrivacyScreen();

    PrivacyScreen(const PrivacyScreen &) = delete;
    PrivacyScreen &operator=(const PrivacyScreen &) = delete;

    // 检测当前 Windows 内核版本是否支持零采集污染的 WDA_EXCLUDEFROMCAPTURE（Build >= 19041）。
    static bool is_supported();

    // 开启或关闭被控端物理纯黑隐私屏。开启成功返回 true，系统不支持或桌面不可用时返回 false。
    bool set_enabled(bool enable, bool follow_input_desktop = false);

    // 立即关闭并同步销毁全部黑幕窗口。
    void stop();

    bool enabled() const { return enabled_.load(std::memory_order_acquire); }

private:
    static LRESULT CALLBACK curtain_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK ctrl_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void thread_main(bool follow_input_desktop);
    bool sync_monitor_curtains(HINSTANCE hinst, std::vector<HWND> &curtains, std::vector<RECT> &rects);
    static void destroy_curtains(std::vector<HWND> &curtains, std::vector<RECT> &rects);

    std::atomic<bool> enabled_{false};
    std::atomic<bool> stop_requested_{false};
    mutable std::mutex mutex_;
    HWND ctrl_hwnd_ = nullptr;
    DWORD thread_id_ = 0;
    std::thread thread_;
};

} // namespace pf::win
