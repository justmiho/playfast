#include "privacy_screen.h"

#include "../log.h"
#include "desktop_util.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <future>

namespace pf::win {

namespace {

constexpr wchar_t kCurtainClassName[] = L"PlayfastPrivacyCurtainWindow";
constexpr wchar_t kControlClassName[] = L"PlayfastPrivacyControlWindow";
constexpr UINT kMsgStop = WM_APP + 210;
constexpr UINT kMsgResync = WM_APP + 211;
constexpr UINT_PTR kTimerKeepTopmost = 1;
constexpr UINT kKeepTopmostIntervalMs = 200;

#ifndef WDA_EXCLUDEFROMCAPTURE
#  define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

struct RtlOsVersionInfoExW {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
};

HINSTANCE current_mod_instance()
{
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&current_mod_instance), &mod)
        != FALSE) {
        return mod;
    }
    return GetModuleHandleW(nullptr);
}

BOOL CALLBACK enum_monitors_cb(HMONITOR, HDC, LPRECT lprcMonitor, LPARAM dwData)
{
    if (lprcMonitor != nullptr && dwData != 0) {
        auto *out = reinterpret_cast<std::vector<RECT> *>(dwData);
        if (lprcMonitor->right > lprcMonitor->left && lprcMonitor->bottom > lprcMonitor->top) {
            out->push_back(*lprcMonitor);
        }
    }
    return TRUE;
}

std::vector<RECT> query_monitor_rects()
{
    std::vector<RECT> rects;
    EnumDisplayMonitors(nullptr, nullptr, &enum_monitors_cb, reinterpret_cast<LPARAM>(&rects));
    if (rects.empty()) {
        const RECT vr = query_virtual_desktop_rect();
        if (vr.right > vr.left && vr.bottom > vr.top) {
            rects.push_back(vr);
        }
    }
    return rects;
}

bool same_rects(const std::vector<RECT> &a, const std::vector<RECT> &b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].left != b[i].left || a[i].top != b[i].top || a[i].right != b[i].right || a[i].bottom != b[i].bottom) {
            return false;
        }
    }
    return true;
}

bool is_interactive_default_desktop()
{
    if (is_current_session_locked()) {
        return false;
    }
    const std::string desk = current_input_desktop_name();
    if (desk.empty()) {
        return true;
    }
    return _stricmp(desk.c_str(), "Default") == 0;
}

} // namespace

PrivacyScreen::~PrivacyScreen()
{
    stop();
}

bool PrivacyScreen::is_supported()
{
    static const bool supported = []() {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll == nullptr) {
            return false;
        }
        using RtlGetVersionFn = LONG(WINAPI *)(RtlOsVersionInfoExW *);
        const auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (fn == nullptr) {
            return false;
        }
        RtlOsVersionInfoExW ver{};
        ver.dwOSVersionInfoSize = sizeof(ver);
        if (fn(&ver) != 0) {
            return false;
        }
        return ver.dwMajorVersion > 10 || (ver.dwMajorVersion == 10 && ver.dwBuildNumber >= 19041);
    }();
    return supported;
}

bool PrivacyScreen::set_enabled(bool enable, bool follow_input_desktop)
{
    if (!enable) {
        stop();
        return true;
    }
    if (!is_supported()) {
        return false;
    }
    if (enabled_.load(std::memory_order_acquire)) {
        return true;
    }

    stop();
    stop_requested_.store(false, std::memory_order_release);

    std::promise<bool> ready_promise;
    std::future<bool> ready_future = ready_promise.get_future();

    try {
        thread_ = std::thread([this, follow_input_desktop, &ready_promise]() {
            ensure_thread_per_monitor_dpi_aware();
            if (follow_input_desktop) {
                sync_thread_to_input_desktop();
            }

            const HINSTANCE hinst = current_mod_instance();
            WNDCLASSEXW cwc{};
            cwc.cbSize = sizeof(cwc);
            cwc.lpfnWndProc = &PrivacyScreen::curtain_wnd_proc;
            cwc.hInstance = hinst;
            cwc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            cwc.lpszClassName = kCurtainClassName;
            RegisterClassExW(&cwc);

            WNDCLASSEXW mwc{};
            mwc.cbSize = sizeof(mwc);
            mwc.lpfnWndProc = &PrivacyScreen::ctrl_wnd_proc;
            mwc.hInstance = hinst;
            mwc.lpszClassName = kControlClassName;
            RegisterClassExW(&mwc);

            HWND ctrl = CreateWindowExW(0, kControlClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hinst, this);
            if (ctrl == nullptr) {
                ready_promise.set_value(false);
                return;
            }

            std::vector<HWND> curtains;
            std::vector<RECT> rects;
            if (is_interactive_default_desktop()) {
                if (!sync_monitor_curtains(hinst, curtains, rects)) {
                    DestroyWindow(ctrl);
                    ready_promise.set_value(false);
                    return;
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                ctrl_hwnd_ = ctrl;
                thread_id_ = GetCurrentThreadId();
            }
            enabled_.store(true, std::memory_order_release);
            SetTimer(ctrl, kTimerKeepTopmost, kKeepTopmostIntervalMs, nullptr);
            ready_promise.set_value(true);

            MSG msg{};
            while (!stop_requested_.load(std::memory_order_acquire) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == kMsgStop) {
                    break;
                }
                if (msg.message == kMsgResync || (msg.message == WM_TIMER && msg.wParam == kTimerKeepTopmost)) {
                    if (!is_interactive_default_desktop()) {
                        if (!curtains.empty()) {
                            destroy_curtains(curtains, rects);
                        }
                    } else {
                        if (follow_input_desktop) {
                            sync_thread_to_input_desktop();
                        }
                        if (!sync_monitor_curtains(hinst, curtains, rects)) {
                            // 切往 UAC 安全桌面或显卡模式瞬态重配期间若创建/校验失败，立刻清场防泄漏，
                            // 但保持守护线程存活，待下一轮 200ms 切回交互桌面时自动重新遮罩物理屏。
                            destroy_curtains(curtains, rects);
                        }
                    }
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            KillTimer(ctrl, kTimerKeepTopmost);
            destroy_curtains(curtains, rects);
            DestroyWindow(ctrl);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (ctrl_hwnd_ == ctrl) {
                    ctrl_hwnd_ = nullptr;
                }
                thread_id_ = 0;
            }
            enabled_.store(false, std::memory_order_release);
        });
    } catch (...) {
        enabled_.store(false, std::memory_order_release);
        return false;
    }

    const bool ok = ready_future.get();
    if (!ok) {
        if (thread_.joinable()) {
            thread_.join();
        }
        enabled_.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void PrivacyScreen::stop()
{
    stop_requested_.store(true, std::memory_order_release);
    HWND ctrl = nullptr;
    DWORD tid = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ctrl = ctrl_hwnd_;
        tid = thread_id_;
    }
    if (ctrl != nullptr) {
        PostMessageW(ctrl, kMsgStop, 0, 0);
    } else if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    enabled_.store(false, std::memory_order_release);
}

void PrivacyScreen::destroy_curtains(std::vector<HWND> &curtains, std::vector<RECT> &rects)
{
    for (HWND h : curtains) {
        if (h != nullptr && IsWindow(h)) {
            ShowWindow(h, SW_HIDE);
            DestroyWindow(h);
        }
    }
    curtains.clear();
    rects.clear();
}

bool PrivacyScreen::sync_monitor_curtains(HINSTANCE hinst, std::vector<HWND> &curtains, std::vector<RECT> &rects)
{
    const std::vector<RECT> target_rects = query_monitor_rects();
    if (target_rects.empty()) {
        destroy_curtains(curtains, rects);
        return true;
    }

    bool all_valid = (curtains.size() == target_rects.size()) && same_rects(rects, target_rects);
    if (all_valid) {
        for (HWND h : curtains) {
            if (h == nullptr || !IsWindow(h)) {
                all_valid = false;
                break;
            }
        }
    }

    if (!all_valid) {
        destroy_curtains(curtains, rects);
        for (const RECT &rc : target_rects) {
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;
            const DWORD ex_style =
                WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
            HWND hwnd = CreateWindowExW(ex_style, kCurtainClassName, L"", WS_POPUP, rc.left, rc.top, w, h, nullptr,
                                        nullptr, hinst, this);
            if (hwnd == nullptr) {
                destroy_curtains(curtains, rects);
                return false;
            }
            SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
            // 必须在 ShowWindow 之前完成 WDA_EXCLUDEFROMCAPTURE 设置并检查返回值，杜绝哪怕 1 帧黑屏进入 DXGI 采集流。
            if (SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE) == FALSE) {
                pf::log(PF_LOG_WARNING, "privacy screen: SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) failed (err=%lu)",
                        GetLastError());
                DestroyWindow(hwnd);
                destroy_curtains(curtains, rects);
                return false;
            }
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            SetWindowPos(hwnd, HWND_TOPMOST, rc.left, rc.top, w, h, SWP_NOACTIVATE | SWP_NOSENDCHANGING);
            curtains.push_back(hwnd);
            rects.push_back(rc);
        }
        return true;
    }

    // 周期性无焦点重申 HWND_TOPMOST，确保任务栏或新弹出的普通置顶通知不会浮到黑幕上方。
    for (size_t i = 0; i < curtains.size(); ++i) {
        const RECT &rc = rects[i];
        SetWindowPos(curtains[i], HWND_TOPMOST, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOSENDCHANGING);
    }
    return true;
}

LRESULT CALLBACK PrivacyScreen::curtain_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wp), &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        FillRect(hdc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        auto *self = reinterpret_cast<PrivacyScreen *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self != nullptr) {
            std::lock_guard<std::mutex> lock(self->mutex_);
            if (self->ctrl_hwnd_ != nullptr) {
                PostMessageW(self->ctrl_hwnd_, kMsgResync, 0, 0);
            }
        }
        return 0;
    }
    case WM_NCCREATE: {
        const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
        if (cs != nullptr) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        return TRUE;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

LRESULT CALLBACK PrivacyScreen::ctrl_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
        if (cs != nullptr) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        return TRUE;
    }
    if (msg == WM_DISPLAYCHANGE) {
        PostMessageW(hwnd, kMsgResync, 0, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace pf::win
