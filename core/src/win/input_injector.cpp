#include "input_injector.h"

#include "desktop_util.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace pf::win {

namespace {

void tag_injected_input(INPUT &input)
{
    if (input.type == INPUT_MOUSE) {
        input.mi.dwExtraInfo = kInjectedInputTag;
    } else if (input.type == INPUT_KEYBOARD) {
        input.ki.dwExtraInfo = kInjectedInputTag;
    }
}

bool send_single_input(const INPUT &input)
{
    INPUT copy = input;
    tag_injected_input(copy);
    return SendInput(1, &copy, sizeof(INPUT)) == 1;
}

bool make_button_input(pf_mouse_button button, bool pressed, INPUT &out)
{
    out = {};
    out.type = INPUT_MOUSE;
    switch (button) {
    case PF_MOUSE_BUTTON_LEFT:
        out.mi.dwFlags = pressed ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        return true;
    case PF_MOUSE_BUTTON_RIGHT:
        out.mi.dwFlags = pressed ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        return true;
    case PF_MOUSE_BUTTON_MIDDLE:
        out.mi.dwFlags = pressed ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        return true;
    case PF_MOUSE_BUTTON_X1:
        out.mi.dwFlags = pressed ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        out.mi.mouseData = XBUTTON1;
        return true;
    case PF_MOUSE_BUTTON_X2:
        out.mi.dwFlags = pressed ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        out.mi.mouseData = XBUTTON2;
        return true;
    }
    return false;
}

bool make_key_input(uint32_t hid_scancode, bool pressed, INPUT &out)
{
    WinKeyMapping mapping{};
    if (!map_hid_to_windows_key(hid_scancode, mapping)) {
        return false;
    }
    out = {};
    out.type = INPUT_KEYBOARD;
    if (mapping.scan_code != 0) {
        out.ki.wScan = mapping.scan_code;
        out.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (mapping.extended) {
            out.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
    } else if (mapping.vk != 0) {
        out.ki.wVk = mapping.vk;
    } else {
        return false;
    }
    if (!pressed) {
        out.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
    return true;
}

} // namespace

bool map_hid_to_windows_key(uint32_t hid_scancode, WinKeyMapping &out)
{
    out = {};
    const auto set_scan = [&](uint16_t scan, bool extended = false) {
        out.scan_code = scan;
        out.extended = extended;
        return true;
    };

    switch (hid_scancode) {
    // 字母 A..Z (USB HID 0x04..0x1D)
    case 0x04: return set_scan(0x1E); // A
    case 0x05: return set_scan(0x30); // B
    case 0x06: return set_scan(0x2E); // C
    case 0x07: return set_scan(0x20); // D
    case 0x08: return set_scan(0x12); // E
    case 0x09: return set_scan(0x21); // F
    case 0x0A: return set_scan(0x22); // G
    case 0x0B: return set_scan(0x23); // H
    case 0x0C: return set_scan(0x17); // I
    case 0x0D: return set_scan(0x24); // J
    case 0x0E: return set_scan(0x25); // K
    case 0x0F: return set_scan(0x26); // L
    case 0x10: return set_scan(0x32); // M
    case 0x11: return set_scan(0x31); // N
    case 0x12: return set_scan(0x18); // O
    case 0x13: return set_scan(0x19); // P
    case 0x14: return set_scan(0x10); // Q
    case 0x15: return set_scan(0x13); // R
    case 0x16: return set_scan(0x1F); // S
    case 0x17: return set_scan(0x14); // T
    case 0x18: return set_scan(0x16); // U
    case 0x19: return set_scan(0x2F); // V
    case 0x1A: return set_scan(0x11); // W
    case 0x1B: return set_scan(0x2D); // X
    case 0x1C: return set_scan(0x15); // Y
    case 0x1D: return set_scan(0x2C); // Z

    // 主键盘数字 1..9, 0 (0x1E..0x27)
    case 0x1E: return set_scan(0x02); // 1
    case 0x1F: return set_scan(0x03); // 2
    case 0x20: return set_scan(0x04); // 3
    case 0x21: return set_scan(0x05); // 4
    case 0x22: return set_scan(0x06); // 5
    case 0x23: return set_scan(0x07); // 6
    case 0x24: return set_scan(0x08); // 7
    case 0x25: return set_scan(0x09); // 8
    case 0x26: return set_scan(0x0A); // 9
    case 0x27: return set_scan(0x0B); // 0

    // 控制键与标点 (0x28..0x39)
    case 0x28: return set_scan(0x1C); // Enter
    case 0x29: return set_scan(0x01); // Escape
    case 0x2A: return set_scan(0x0E); // Backspace
    case 0x2B: return set_scan(0x0F); // Tab
    case 0x2C: return set_scan(0x39); // Space
    case 0x2D: return set_scan(0x0C); // -
    case 0x2E: return set_scan(0x0D); // =
    case 0x2F: return set_scan(0x1A); // [
    case 0x30: return set_scan(0x1B); // ]
    case 0x31: return set_scan(0x2B); // backslash
    case 0x32: return set_scan(0x2B); // Non-US #
    case 0x33: return set_scan(0x27); // ;
    case 0x34: return set_scan(0x28); // '
    case 0x35: return set_scan(0x29); // `
    case 0x36: return set_scan(0x33); // ,
    case 0x37: return set_scan(0x34); // .
    case 0x38: return set_scan(0x35); // /
    case 0x39: return set_scan(0x3A); // CapsLock

    // 功能键 F1..F12 (0x3A..0x45)
    case 0x3A: return set_scan(0x3B); // F1
    case 0x3B: return set_scan(0x3C); // F2
    case 0x3C: return set_scan(0x3D); // F3
    case 0x3D: return set_scan(0x3E); // F4
    case 0x3E: return set_scan(0x3F); // F5
    case 0x3F: return set_scan(0x40); // F6
    case 0x40: return set_scan(0x41); // F7
    case 0x41: return set_scan(0x42); // F8
    case 0x42: return set_scan(0x43); // F9
    case 0x43: return set_scan(0x44); // F10
    case 0x44: return set_scan(0x57); // F11
    case 0x45: return set_scan(0x58); // F12

    // 系统与导航键 (0x46..0x52)
    case 0x46: return set_scan(0x37, true); // PrintScreen
    case 0x47: return set_scan(0x46);       // ScrollLock
    case 0x48:
        out.vk = VK_PAUSE;
        return true;                        // Pause
    case 0x49: return set_scan(0x52, true); // Insert
    case 0x4A: return set_scan(0x47, true); // Home
    case 0x4B: return set_scan(0x49, true); // PageUp
    case 0x4C: return set_scan(0x53, true); // Delete
    case 0x4D: return set_scan(0x4F, true); // End
    case 0x4E: return set_scan(0x51, true); // PageDown
    case 0x4F: return set_scan(0x4D, true); // Right
    case 0x50: return set_scan(0x4B, true); // Left
    case 0x51: return set_scan(0x50, true); // Down
    case 0x52: return set_scan(0x48, true); // Up

    // 小键盘 (0x53..0x63)
    case 0x53: return set_scan(0x45, true); // NumLock
    case 0x54: return set_scan(0x35, true); // KP /
    case 0x55: return set_scan(0x37);       // KP *
    case 0x56: return set_scan(0x4A);       // KP -
    case 0x57: return set_scan(0x4E);       // KP +
    case 0x58: return set_scan(0x1C, true); // KP Enter
    case 0x59: return set_scan(0x4F);       // KP 1
    case 0x5A: return set_scan(0x50);       // KP 2
    case 0x5B: return set_scan(0x51);       // KP 3
    case 0x5C: return set_scan(0x4B);       // KP 4
    case 0x5D: return set_scan(0x4C);       // KP 5
    case 0x5E: return set_scan(0x4D);       // KP 6
    case 0x5F: return set_scan(0x47);       // KP 7
    case 0x60: return set_scan(0x48);       // KP 8
    case 0x61: return set_scan(0x49);       // KP 9
    case 0x62: return set_scan(0x52);       // KP 0
    case 0x63: return set_scan(0x53);       // KP .

    // 扩展标准键与 F13..F24 (0x64..0x73)
    case 0x64: return set_scan(0x56);       // Non-US backslash
    case 0x65: return set_scan(0x5D, true); // Application / Menu
    case 0x67: return set_scan(0x59);       // KP =
    case 0x68: return set_scan(0x64);       // F13
    case 0x69: return set_scan(0x65);       // F14
    case 0x6A: return set_scan(0x66);       // F15
    case 0x6B: return set_scan(0x67);       // F16
    case 0x6C: return set_scan(0x68);       // F17
    case 0x6D: return set_scan(0x69);       // F18
    case 0x6E: return set_scan(0x6A);       // F19
    case 0x6F: return set_scan(0x6B);       // F20
    case 0x70: return set_scan(0x6C);       // F21
    case 0x71: return set_scan(0x6D);       // F22
    case 0x72: return set_scan(0x6E);       // F23
    case 0x73: return set_scan(0x76);       // F24

    // 8 个修饰键 (0xE0..0xE7)
    case 0xE0: return set_scan(0x1D);       // Left Ctrl
    case 0xE1: return set_scan(0x2A);       // Left Shift
    case 0xE2: return set_scan(0x38);       // Left Alt
    case 0xE3: return set_scan(0x5B, true); // Left Win/GUI
    case 0xE4: return set_scan(0x1D, true); // Right Ctrl
    case 0xE5: return set_scan(0x36);       // Right Shift
    case 0xE6: return set_scan(0x38, true); // Right Alt
    case 0xE7: return set_scan(0x5C, true); // Right Win/GUI

    default:
        return false;
    }
}

bool map_pointer_to_virtual_desktop(float frame_x, float frame_y, uint32_t frame_w, uint32_t frame_h,
                                    const RECT &output_rect, const RECT &virtual_screen, LONG &abs_x, LONG &abs_y)
{
    const LONG out_w = output_rect.right - output_rect.left;
    const LONG out_h = output_rect.bottom - output_rect.top;
    const LONG virt_w = virtual_screen.right - virtual_screen.left;
    const LONG virt_h = virtual_screen.bottom - virtual_screen.top;
    if (frame_w == 0 || frame_h == 0 || out_w <= 0 || out_h <= 0 || virt_w <= 0 || virt_h <= 0
        || !std::isfinite(frame_x) || !std::isfinite(frame_y)) {
        return false;
    }

    // 按当前采集画面归一化到 [0, 1]，再投影到被采集显示器在 Windows 虚拟桌面中的矩形区域。
    const double u = std::clamp(static_cast<double>(frame_x) / static_cast<double>(frame_w), 0.0, 1.0);
    const double v = std::clamp(static_cast<double>(frame_y) / static_cast<double>(frame_h), 0.0, 1.0);

    const double max_out_x = out_w > 1 ? static_cast<double>(out_w - 1) : 0.0;
    const double max_out_y = out_h > 1 ? static_cast<double>(out_h - 1) : 0.0;
    const double desk_x = static_cast<double>(output_rect.left) + u * max_out_x;
    const double desk_y = static_cast<double>(output_rect.top) + v * max_out_y;

    const double denom_x = virt_w > 1 ? static_cast<double>(virt_w - 1) : 1.0;
    const double denom_y = virt_h > 1 ? static_cast<double>(virt_h - 1) : 1.0;
    const double norm_x = std::clamp((desk_x - static_cast<double>(virtual_screen.left)) / denom_x, 0.0, 1.0);
    const double norm_y = std::clamp((desk_y - static_cast<double>(virtual_screen.top)) / denom_y, 0.0, 1.0);

    abs_x = static_cast<LONG>(std::llround(norm_x * 65535.0));
    abs_y = static_cast<LONG>(std::llround(norm_y * 65535.0));
    return true;
}

WinInputInjector::~WinInputInjector()
{
    release_all();
}

bool WinInputInjector::inject(const pf_input_event &event, uint32_t frame_w, uint32_t frame_h, const RECT &output_rect)
{
    if (follow_input_desktop_) {
        sync_thread_to_input_desktop();
    }
    switch (event.type) {
    case PF_INPUT_POINTER_MOTION:
        return inject_pointer_motion(event.x, event.y, frame_w, frame_h, output_rect);
    case PF_INPUT_POINTER_RELATIVE:
        return inject_pointer_relative(event.x, event.y);
    case PF_INPUT_POINTER_BUTTON:
        return inject_pointer_button(static_cast<pf_mouse_button>(event.code), event.pressed != 0);
    case PF_INPUT_POINTER_WHEEL:
        return inject_pointer_wheel(event.x, event.y);
    case PF_INPUT_KEY:
        return inject_key(event.code, event.pressed != 0);
    }
    return true;
}

bool WinInputInjector::inject_pointer_motion(float x, float y, uint32_t frame_w, uint32_t frame_h,
                                             const RECT &output_rect)
{
    rel_rem_x_ = 0.0;
    rel_rem_y_ = 0.0;

    const RECT virtual_screen = query_virtual_desktop_rect();

    LONG abs_x = 0;
    LONG abs_y = 0;
    if (!map_pointer_to_virtual_desktop(x, y, frame_w, frame_h, output_rect, virtual_screen, abs_x, abs_y)) {
        return true;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = abs_x;
    input.mi.dy = abs_y;
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    return send_single_input(input);
}

bool WinInputInjector::inject_pointer_relative(float dx, float dy)
{
    if (!std::isfinite(dx) || !std::isfinite(dy)) {
        return true;
    }
    const double clamped_dx = std::clamp(static_cast<double>(dx), -32768.0, 32767.0);
    const double clamped_dy = std::clamp(static_cast<double>(dy), -32768.0, 32767.0);
    const double total_x = std::clamp(clamped_dx + rel_rem_x_, -65535.0, 65535.0);
    const double total_y = std::clamp(clamped_dy + rel_rem_y_, -65535.0, 65535.0);
    const LONG step_x = static_cast<LONG>(std::trunc(total_x));
    const LONG step_y = static_cast<LONG>(std::trunc(total_y));
    rel_rem_x_ = total_x - static_cast<double>(step_x);
    rel_rem_y_ = total_y - static_cast<double>(step_y);
    if (step_x == 0 && step_y == 0) {
        return true;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = step_x;
    input.mi.dy = step_y;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    return send_single_input(input);
}

bool WinInputInjector::inject_pointer_button(pf_mouse_button button, bool pressed)
{
    INPUT input{};
    if (!make_button_input(button, pressed, input)) {
        return true;
    }
    const uint32_t code = static_cast<uint32_t>(button);
    const bool ok = send_single_input(input);
    if (ok) {
        if (pressed) {
            pressed_buttons_.insert(code);
        } else {
            pressed_buttons_.erase(code);
        }
    } else if (!pressed) {
        pressed_buttons_.erase(code);
    }
    return ok;
}

bool WinInputInjector::inject_pointer_wheel(float dx, float dy)
{
    bool ok = true;
    constexpr double kMaxWheelScaled = 120.0 * static_cast<double>(WHEEL_DELTA);
    if (std::isfinite(dy) && dy != 0.0f) {
        const double scaled = std::clamp(static_cast<double>(dy) * static_cast<double>(WHEEL_DELTA) + wheel_rem_y_,
                                         -kMaxWheelScaled, kMaxWheelScaled);
        const long delta = static_cast<long>(std::trunc(scaled));
        wheel_rem_y_ = scaled - static_cast<double>(delta);
        if (delta != 0) {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = MOUSEEVENTF_WHEEL;
            input.mi.mouseData = static_cast<DWORD>(delta);
            ok = send_single_input(input) && ok;
        }
    }
    if (std::isfinite(dx) && dx != 0.0f) {
        const double scaled = std::clamp(static_cast<double>(dx) * static_cast<double>(WHEEL_DELTA) + wheel_rem_x_,
                                         -kMaxWheelScaled, kMaxWheelScaled);
        const long delta = static_cast<long>(std::trunc(scaled));
        wheel_rem_x_ = scaled - static_cast<double>(delta);
        if (delta != 0) {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = MOUSEEVENTF_HWHEEL;
            input.mi.mouseData = static_cast<DWORD>(delta);
            ok = send_single_input(input) && ok;
        }
    }
    return ok;
}

bool WinInputInjector::inject_key(uint32_t hid_scancode, bool pressed)
{
    INPUT input{};
    if (!make_key_input(hid_scancode, pressed, input)) {
        return true;
    }
    const bool ok = send_single_input(input);
    if (ok) {
        if (pressed) {
            pressed_keys_.insert(hid_scancode);
        } else {
            pressed_keys_.erase(hid_scancode);
        }
    } else if (!pressed) {
        pressed_keys_.erase(hid_scancode);
    }
    return ok;
}

void WinInputInjector::release_all()
{
    std::vector<INPUT> inputs;
    inputs.reserve(pressed_keys_.size() + pressed_buttons_.size());

    for (const uint32_t hid : pressed_keys_) {
        INPUT input{};
        if (make_key_input(hid, false, input)) {
            inputs.push_back(input);
        }
    }
    pressed_keys_.clear();

    for (const uint32_t code : pressed_buttons_) {
        INPUT input{};
        if (make_button_input(static_cast<pf_mouse_button>(code), false, input)) {
            inputs.push_back(input);
        }
    }
    pressed_buttons_.clear();

    rel_rem_x_ = 0.0;
    rel_rem_y_ = 0.0;
    wheel_rem_x_ = 0.0;
    wheel_rem_y_ = 0.0;

    if (!inputs.empty()) {
        for (INPUT &in : inputs) {
            tag_injected_input(in);
        }
        SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    }
}

} // namespace pf::win
