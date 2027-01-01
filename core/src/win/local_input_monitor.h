// Windows 被控端本机物理键鼠监听器（基于 Raw Input API + HWND_MESSAGE 隐藏消息窗口）。
//
// 为什么不用全局低级钩子（WH_KEYBOARD_LL / WH_MOUSE_LL）：
//   - Raw Input 不拦截系统输入管线，不增加任何键鼠输入延迟，也不会被系统因短暂忙顿静默摘钩；
//   - Windows 内核对所有 SendInput / mouse_event / keybd_event 注入事件的 RAWINPUTHEADER::hDevice 恒置 NULL，
//     配合 WinInputInjector 写入的 kInjectedInputTag，能 100% 区分“真实物理键鼠”与“远端控制注入”。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <vector>

namespace pf::win {

enum class LocalInputKind : uint8_t {
    none = 0,
    discrete = 1,     // 物理键盘按键、物理鼠标按键或滚轮
    mouse_motion = 2, // 物理鼠标移动增量 (dx, dy)
    local_pause = 3,  // 物理 Pause 按下；仍按普通离散输入处理抢占
    privacy_escape = 4, // 物理 Ctrl+Alt+P 按下：紧急解除被控端隐私黑屏
};

struct RawMouseBaseline {
    bool has_abs = false;
    LONG last_abs_x = 0;
    LONG last_abs_y = 0;
    bool phys_ctrl_down = false;
    bool phys_alt_down = false;
};

// 纯分类逻辑（便于离线单元测试）：从 RAWINPUT 过滤掉所有软件注入与无效事件，
// 仅对真实物理设备输入产出 LocalInputKind 与位移增量。
LocalInputKind classify_raw_input(const RAWINPUT &raw, RawMouseBaseline &baseline, int32_t &dx, int32_t &dy);

class LocalInputMonitor {
public:
    using Callback = std::function<void(LocalInputKind kind, int32_t dx, int32_t dy)>;

    LocalInputMonitor() = default;
    ~LocalInputMonitor();

    LocalInputMonitor(const LocalInputMonitor &) = delete;
    LocalInputMonitor &operator=(const LocalInputMonitor &) = delete;

    // 启动后台 Raw Input 监听线程；窗口与设备注册就绪后同步返回。
    // follow_input_desktop 为 true 时在桌面切换（如锁屏/UAC）后自动重建监听窗口跟随新桌面。
    bool start(Callback callback, std::string &error, bool follow_input_desktop = false);
    void stop();

    bool running() const { return running_.load(std::memory_order_acquire); }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void handle_wm_input(HRAWINPUT handle);
    void thread_main(std::promise<bool> *ready_promise, std::string *start_error);

    Callback callback_;
    bool follow_input_desktop_ = false;
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> running_{false};
    std::atomic<HWND> hwnd_{nullptr};
    std::thread thread_;
    RawMouseBaseline baseline_{};
    std::vector<uint8_t> raw_buf_;
};

} // namespace pf::win
