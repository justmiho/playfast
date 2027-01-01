#include "local_input_monitor.h"

#include "desktop_util.h"
#include "input_injector.h"

#include <chrono>
#include <cstring>
#include <future>

namespace pf::win {

namespace {

constexpr wchar_t kMonitorWindowClass[] = L"PlayfastLocalInputMonitorWindow";

HINSTANCE current_module_instance()
{
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&current_module_instance), &mod)
        != FALSE) {
        return mod;
    }
    return GetModuleHandleW(nullptr);
}

bool ensure_window_class(HINSTANCE hinst, WNDPROC proc, std::string &error)
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = hinst;
    wc.lpszClassName = kMonitorWindowClass;
    if (RegisterClassExW(&wc) != 0) {
        return true;
    }
    const DWORD err = GetLastError();
    if (err == ERROR_CLASS_ALREADY_EXISTS) {
        return true;
    }
    error = "RegisterClassExW failed (err=" + std::to_string(err) + ")";
    return false;
}

bool register_raw_devices(HWND hwnd, bool enable, std::string &error)
{
    RAWINPUTDEVICE devs[2]{};
    // Generic Desktop: Mouse (0x01 / 0x02)
    devs[0].usUsagePage = 0x01;
    devs[0].usUsage = 0x02;
    devs[0].dwFlags = enable ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    devs[0].hwndTarget = enable ? hwnd : nullptr;

    // Generic Desktop: Keyboard (0x01 / 0x06)
    devs[1].usUsagePage = 0x01;
    devs[1].usUsage = 0x06;
    devs[1].dwFlags = enable ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    devs[1].hwndTarget = enable ? hwnd : nullptr;

    if (RegisterRawInputDevices(devs, 2, sizeof(RAWINPUTDEVICE)) == FALSE) {
        error = "RegisterRawInputDevices failed (err=" + std::to_string(GetLastError()) + ")";
        return false;
    }
    return true;
}

int32_t scale_abs_delta(LONG diff)
{
    if (diff == 0) {
        return 0;
    }
    // 绝对坐标范围通常为 [0, 65535]；换算成约略像素位移（~2048px 桌面尺度），保留最小 ±1 信号。
    const LONG scaled = diff / 32;
    if (scaled != 0) {
        return static_cast<int32_t>(scaled);
    }
    return diff > 0 ? 1 : -1;
}

} // namespace

LocalInputKind classify_raw_input(const RAWINPUT &raw, RawMouseBaseline &baseline, int32_t &dx, int32_t &dy)
{
    dx = 0;
    dy = 0;

    // 规则 1：Windows 对所有 SendInput / mouse_event / keybd_event 注入事件的 hDevice 恒为 NULL。
    if (raw.header.hDevice == nullptr) {
        return LocalInputKind::none;
    }

    if (raw.header.dwType == RIM_TYPEKEYBOARD) {
        const RAWKEYBOARD &kb = raw.data.keyboard;
        // 规则 2：双重核对 ExtraInformation 标签，绝不自激。
        if (kb.ExtraInformation == static_cast<ULONG>(kInjectedInputTag)) {
            return LocalInputKind::none;
        }
        // 0xFF 是硬件扫描码序列里的前缀占位虚码（例如 Pause/PrintScreen 拆分），忽略即可。
        if (kb.VKey == 0xFF) {
            return LocalInputKind::none;
        }
        const bool is_break = (kb.Flags & RI_KEY_BREAK) != 0;
        if (kb.VKey == VK_CONTROL || kb.VKey == VK_LCONTROL || kb.VKey == VK_RCONTROL) {
            baseline.phys_ctrl_down = !is_break;
        } else if (kb.VKey == VK_MENU || kb.VKey == VK_LMENU || kb.VKey == VK_RMENU) {
            baseline.phys_alt_down = !is_break;
        } else if (kb.VKey == 'P' && !is_break && baseline.phys_ctrl_down && baseline.phys_alt_down) {
            return LocalInputKind::privacy_escape;
        }
        if (kb.VKey == VK_PAUSE && !(kb.Flags & RI_KEY_BREAK)) return LocalInputKind::local_pause;
        return LocalInputKind::discrete;
    }

    if (raw.header.dwType == RIM_TYPEMOUSE) {
        const RAWMOUSE &ms = raw.data.mouse;
        if (ms.ulExtraInformation == static_cast<ULONG>(kInjectedInputTag)) {
            return LocalInputKind::none;
        }
        if (ms.usButtonFlags != 0) {
            return LocalInputKind::discrete;
        }
        if ((ms.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
            if (!baseline.has_abs) {
                baseline.has_abs = true;
                baseline.last_abs_x = ms.lLastX;
                baseline.last_abs_y = ms.lLastY;
                return LocalInputKind::none;
            }
            const LONG raw_dx = ms.lLastX - baseline.last_abs_x;
            const LONG raw_dy = ms.lLastY - baseline.last_abs_y;
            baseline.last_abs_x = ms.lLastX;
            baseline.last_abs_y = ms.lLastY;
            if (raw_dx == 0 && raw_dy == 0) {
                return LocalInputKind::none;
            }
            dx = scale_abs_delta(raw_dx);
            dy = scale_abs_delta(raw_dy);
            return LocalInputKind::mouse_motion;
        }
        if (ms.lLastX != 0 || ms.lLastY != 0) {
            dx = static_cast<int32_t>(ms.lLastX);
            dy = static_cast<int32_t>(ms.lLastY);
            return LocalInputKind::mouse_motion;
        }
        return LocalInputKind::none;
    }

    return LocalInputKind::none;
}

LocalInputMonitor::~LocalInputMonitor()
{
    stop();
}

bool LocalInputMonitor::start(Callback callback, std::string &error, bool follow_input_desktop)
{
    stop();
    callback_ = std::move(callback);
    follow_input_desktop_ = follow_input_desktop;
    stop_requested_.store(false, std::memory_order_release);
    baseline_ = {};

    std::promise<bool> ready_promise;
    std::future<bool> ready_future = ready_promise.get_future();
    std::string start_error;

    thread_ = std::thread(&LocalInputMonitor::thread_main, this, &ready_promise, &start_error);
    const bool ok = ready_future.get();
    if (!ok) {
        if (thread_.joinable()) {
            thread_.join();
        }
        error = start_error;
        return false;
    }
    return true;
}

void LocalInputMonitor::stop()
{
    stop_requested_.store(true, std::memory_order_release);
    const HWND hwnd = hwnd_.load(std::memory_order_acquire);
    if (hwnd != nullptr) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    hwnd_.store(nullptr, std::memory_order_release);
    running_.store(false, std::memory_order_release);
}

LRESULT CALLBACK LocalInputMonitor::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    constexpr UINT_PTR kTimerDesktopPoll = 1;
    if (msg == WM_NCCREATE) {
        const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    auto *self = reinterpret_cast<LocalInputMonitor *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_INPUT:
        if (self != nullptr) {
            self->handle_wm_input(reinterpret_cast<HRAWINPUT>(lp));
        }
        return 0;
    case WM_TIMER:
        if (wp == kTimerDesktopPoll && self != nullptr && self->follow_input_desktop_) {
            const std::string active = current_input_desktop_name();
            const std::string current = current_thread_desktop_name();
            if (!active.empty() && _stricmp(active.c_str(), current.c_str()) != 0) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
        }
        return 0;
    case WM_CLOSE: {
        std::string ignore_err;
        register_raw_devices(hwnd, false, ignore_err);
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void LocalInputMonitor::handle_wm_input(HRAWINPUT handle)
{
    if (!callback_ || handle == nullptr) {
        return;
    }

    alignas(RAWINPUT) uint8_t stack_buf[128];
    UINT size = sizeof(stack_buf);
    UINT got = GetRawInputData(handle, RID_INPUT, stack_buf, &size, sizeof(RAWINPUTHEADER));
    const RAWINPUT *raw = nullptr;

    if (got != static_cast<UINT>(-1) && got >= sizeof(RAWINPUTHEADER)) {
        raw = reinterpret_cast<const RAWINPUT *>(stack_buf);
    } else {
        size = 0;
        if (GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0
            || size < sizeof(RAWINPUTHEADER) || size > 4096) {
            return;
        }
        if (raw_buf_.size() < size) {
            raw_buf_.resize(size);
        }
        got = GetRawInputData(handle, RID_INPUT, raw_buf_.data(), &size, sizeof(RAWINPUTHEADER));
        if (got == static_cast<UINT>(-1) || got < sizeof(RAWINPUTHEADER)) {
            return;
        }
        raw = reinterpret_cast<const RAWINPUT *>(raw_buf_.data());
    }

    int32_t dx = 0;
    int32_t dy = 0;
    const LocalInputKind kind = classify_raw_input(*raw, baseline_, dx, dy);
    if (kind != LocalInputKind::none) {
        callback_(kind, dx, dy);
    }
}

void LocalInputMonitor::thread_main(std::promise<bool> *ready_promise, std::string *start_error)
{
    constexpr UINT_PTR kTimerDesktopPoll = 1;
    const HINSTANCE hinst = current_module_instance();
    std::string err;
    if (!ensure_window_class(hinst, &LocalInputMonitor::wnd_proc, err)) {
        *start_error = err;
        ready_promise->set_value(false);
        return;
    }

    bool signaled_ready = false;
    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (follow_input_desktop_) {
            sync_thread_to_input_desktop();
        }

        HWND hwnd = CreateWindowExW(0, kMonitorWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hinst, this);
        if (hwnd == nullptr) {
            if (!signaled_ready) {
                *start_error = "CreateWindowExW(HWND_MESSAGE) failed (err=" + std::to_string(GetLastError()) + ")";
                ready_promise->set_value(false);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        if (!register_raw_devices(hwnd, true, err)) {
            DestroyWindow(hwnd);
            if (!signaled_ready) {
                *start_error = err;
                ready_promise->set_value(false);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        if (follow_input_desktop_) {
            SetTimer(hwnd, kTimerDesktopPoll, 500, nullptr);
        }

        hwnd_.store(hwnd, std::memory_order_release);
        running_.store(true, std::memory_order_release);
        if (!signaled_ready) {
            signaled_ready = true;
            ready_promise->set_value(true);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        hwnd_.store(nullptr, std::memory_order_release);
        if (!follow_input_desktop_) {
            break;
        }
    }

    hwnd_.store(nullptr, std::memory_order_release);
    running_.store(false, std::memory_order_release);
}

} // namespace pf::win
