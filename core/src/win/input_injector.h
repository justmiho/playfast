// Windows 被控端操作系统级键鼠输入注入（SendInput）。
//   - 绝对鼠标定位：按被采集输出矩形 + Windows 虚拟桌面（含多显示器负坐标与 DPI 缩放）做比例映射。
//   - 键盘注入：将 USB HID Usage Page 0x07 扫描码转换为 Windows Set 1 硬件扫描码（KEYEVENTF_SCANCODE），
//     不受远端/本机键盘布局与输入法影响。
//   - 防粘键：追踪已按下的键与鼠标键，控制端断连或被控端退出时自动补发松开事件。
#pragma once

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include "playfast/core.h"

#include <cstdint>
#include <unordered_set>

namespace pf::win {

// 写入本进程 SendInput 事件的 dwExtraInfo 标签（"PFIN"），配合 Raw Input 的 hDevice != NULL
// 双重区分“控制端远端注入输入”与“被控端本机物理键鼠输入”。
constexpr ULONG_PTR kInjectedInputTag = 0x5046494Eu;

struct WinKeyMapping {
    uint16_t scan_code = 0; // Set 1 硬件扫描码（使用 KEYEVENTF_SCANCODE）
    uint16_t vk = 0;        // 特殊键（如 Pause）回退使用的虚拟键码
    bool extended = false;  // 是否需要 KEYEVENTF_EXTENDEDKEY
};

// 将 USB HID Usage Page 0x07 扫描码（与 SDL_Scancode 一致）映射为 Windows SendInput 键码。
bool map_hid_to_windows_key(uint32_t hid_scancode, WinKeyMapping &out);

// 将远程画面像素坐标 (frame_x, frame_y) 映射到 Windows 虚拟桌面 SendInput 绝对坐标 [0, 65535]。
// 先按 (frame_w, frame_h) 归一化，再按 output_rect 与 virtual_screen 投影：
// 即使宿主进程未声明 DPI Awareness、output_rect 处于逻辑 DPI 坐标，缩放因子也会在分子分母中抵消。
bool map_pointer_to_virtual_desktop(float frame_x, float frame_y, uint32_t frame_w, uint32_t frame_h,
                                    const RECT &output_rect, const RECT &virtual_screen, LONG &abs_x, LONG &abs_y);

class WinInputInjector {
public:
    WinInputInjector() = default;
    ~WinInputInjector();

    WinInputInjector(const WinInputInjector &) = delete;
    WinInputInjector &operator=(const WinInputInjector &) = delete;

    // 注入一条有序去重后的输入事件；调用方应在同一线程（控制线程）内串行调用。
    // 返回 false 表示操作系统拒绝注入（例如普通用户态遇到管理员前台窗口触发 UIPI 拦截或处于安全桌面）。
    bool inject(const pf_input_event &event, uint32_t frame_w, uint32_t frame_h, const RECT &output_rect);

    // 释放所有已按下但尚未收到松开的键盘按键和鼠标按键，并清空小数滚轮余数。
    void release_all();

    // 开启后在每次注入前同步当前线程到活动输入桌面（用于 SYSTEM 服务在锁屏/登录/UAC 桌面持续注入）。
    void set_follow_input_desktop(bool enable) { follow_input_desktop_ = enable; }

private:
    bool inject_pointer_motion(float x, float y, uint32_t frame_w, uint32_t frame_h, const RECT &output_rect);
    bool inject_pointer_relative(float dx, float dy);
    bool inject_pointer_button(pf_mouse_button button, bool pressed);
    bool inject_pointer_wheel(float dx, float dy);
    bool inject_key(uint32_t hid_scancode, bool pressed);

    bool follow_input_desktop_ = false;
    std::unordered_set<uint32_t> pressed_keys_;
    std::unordered_set<uint32_t> pressed_buttons_;
    double rel_rem_x_ = 0.0;
    double rel_rem_y_ = 0.0;
    double wheel_rem_x_ = 0.0;
    double wheel_rem_y_ = 0.0;
};

} // namespace pf::win
