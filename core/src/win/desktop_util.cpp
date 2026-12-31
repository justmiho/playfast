#include "desktop_util.h"

#include <cstring>
#include <thread>
#include <vector>

namespace pf::win {

namespace {

uint32_t query_token_integrity_rid(HANDLE token, bool *out_ok = nullptr)
{
    if (out_ok != nullptr) {
        *out_ok = false;
    }
    uint8_t buf[128] = {};
    DWORD needed = 0;
    if (!GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &needed)) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const auto *til = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(buf);
    if (til->Label.Sid == nullptr || !IsValidSid(til->Label.Sid)) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const UCHAR *count = GetSidSubAuthorityCount(til->Label.Sid);
    if (count == nullptr || *count == 0) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    const DWORD *rid = GetSidSubAuthority(til->Label.Sid, static_cast<DWORD>(*count - 1));
    if (rid == nullptr) {
        return SECURITY_MANDATORY_MEDIUM_RID;
    }
    if (out_ok != nullptr) {
        *out_ok = true;
    }
    return static_cast<uint32_t>(*rid);
}

bool query_token_ui_access(HANDLE token)
{
    DWORD ui_access = 0;
    DWORD ret_len = 0;
    return GetTokenInformation(token, TokenUIAccess, &ui_access, sizeof(ui_access), &ret_len) != FALSE
        && ui_access != 0;
}

struct SelfPrivilegeInfo {
    uint32_t integrity_rid = SECURITY_MANDATORY_MEDIUM_RID;
    bool integrity_known = false;
    bool has_ui_access = false;
};

const SelfPrivilegeInfo &self_privilege_info()
{
    static const SelfPrivilegeInfo info = [] {
        SelfPrivilegeInfo out{};
        HANDLE tok = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            out.integrity_rid = query_token_integrity_rid(tok, &out.integrity_known);
            out.has_ui_access = query_token_ui_access(tok);
            CloseHandle(tok);
        }
        return out;
    }();
    return info;
}

struct VirtualDesktopAccum {
    RECT bounds{};
    bool has_any = false;
};

BOOL CALLBACK accumulate_monitor_rect_proc(HMONITOR monitor, HDC /*hdc*/, LPRECT /*clip_rect*/, LPARAM user_data)
{
    auto *acc = reinterpret_cast<VirtualDesktopAccum *>(user_data);
    if (acc == nullptr) {
        return FALSE;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return TRUE;
    }
    if (mi.rcMonitor.right <= mi.rcMonitor.left || mi.rcMonitor.bottom <= mi.rcMonitor.top) {
        return TRUE;
    }
    if (!acc->has_any) {
        acc->bounds = mi.rcMonitor;
        acc->has_any = true;
    } else {
        if (mi.rcMonitor.left < acc->bounds.left) {
            acc->bounds.left = mi.rcMonitor.left;
        }
        if (mi.rcMonitor.top < acc->bounds.top) {
            acc->bounds.top = mi.rcMonitor.top;
        }
        if (mi.rcMonitor.right > acc->bounds.right) {
            acc->bounds.right = mi.rcMonitor.right;
        }
        if (mi.rcMonitor.bottom > acc->bounds.bottom) {
            acc->bounds.bottom = mi.rcMonitor.bottom;
        }
    }
    return TRUE;
}

std::string desktop_name_from_handle(HDESK desk)
{
    if (desk == nullptr) {
        return {};
    }
    char name[256] = {};
    DWORD needed = 0;
    if (!GetUserObjectInformationA(desk, UOI_NAME, name, static_cast<DWORD>(sizeof(name) - 1), &needed)) {
        return {};
    }
    name[sizeof(name) - 1] = '\0';
    return std::string(name);
}

} // namespace

std::string current_thread_desktop_name()
{
    return desktop_name_from_handle(GetThreadDesktop(GetCurrentThreadId()));
}

std::string current_input_desktop_name()
{
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (input == nullptr) {
        return {};
    }
    std::string name = desktop_name_from_handle(input);
    CloseDesktop(input);
    return name;
}

bool sync_thread_to_input_desktop(std::string *out_desktop_name)
{
    constexpr ACCESS_MASK kDesktopAccess = DESKTOP_CREATEMENU | DESKTOP_CREATEWINDOW | DESKTOP_ENUMERATE
        | DESKTOP_HOOKCONTROL | DESKTOP_JOURNALPLAYBACK | DESKTOP_JOURNALRECORD | DESKTOP_READOBJECTS
        | DESKTOP_SWITCHDESKTOP | DESKTOP_WRITEOBJECTS;

    HDESK input = OpenInputDesktop(0, FALSE, kDesktopAccess);
    if (input == nullptr) {
        // 退一步以最小必要权限重试（部分权限受限场景下 GENERIC_ALL / 写菜单可能被拒绝）。
        input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP);
        if (input == nullptr) {
            return false;
        }
    }

    const std::string input_name = desktop_name_from_handle(input);
    const std::string current_name = current_thread_desktop_name();
    if (!input_name.empty() && _stricmp(input_name.c_str(), current_name.c_str()) == 0) {
        CloseDesktop(input);
        return false;
    }

    const BOOL switched = SetThreadDesktop(input);
    CloseDesktop(input);
    if (!switched) {
        return false;
    }
    if (out_desktop_name != nullptr) {
        *out_desktop_name = input_name;
    }
    return true;
}

bool is_shell_desktop_window(HWND hwnd)
{
    if (hwnd == nullptr) {
        return false;
    }
    if (hwnd == GetShellWindow()) {
        return true;
    }
    wchar_t cls[64] = {};
    if (GetClassNameW(hwnd, cls, static_cast<int>(sizeof(cls) / sizeof(cls[0]))) <= 0) {
        return false;
    }
    return _wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 || _wcsicmp(cls, L"Shell_TrayWnd") == 0
        || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

void ensure_thread_per_monitor_dpi_aware()
{
    using SetThreadDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI *)(DPI_AWARENESS_CONTEXT);
    static const SetThreadDpiAwarenessContextFn fn = []() -> SetThreadDpiAwarenessContextFn {
        if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
            return reinterpret_cast<SetThreadDpiAwarenessContextFn>(
                GetProcAddress(user32, "SetThreadDpiAwarenessContext"));
        }
        return nullptr;
    }();
    if (fn != nullptr) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

RECT query_virtual_desktop_rect()
{
    VirtualDesktopAccum acc{};
    if (EnumDisplayMonitors(nullptr, nullptr, &accumulate_monitor_rect_proc, reinterpret_cast<LPARAM>(&acc)) != FALSE
        && acc.has_any && acc.bounds.right > acc.bounds.left && acc.bounds.bottom > acc.bounds.top) {
        return acc.bounds;
    }
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return RECT{vx, vy, vx + vw, vy + vh};
}

uint32_t current_process_integrity_rid()
{
    return self_privilege_info().integrity_rid;
}

bool is_window_elevated_above_self(HWND hwnd)
{
    if (hwnd == nullptr) {
        return false;
    }
    const SelfPrivilegeInfo &self = self_privilege_info();
    if (!self.integrity_known || self.integrity_rid >= SECURITY_MANDATORY_SYSTEM_RID) {
        return false;
    }
    DWORD pid = 0;
    if (GetWindowThreadProcessId(hwnd, &pid) == 0 || pid == 0 || pid == GetCurrentProcessId()) {
        return false;
    }
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == nullptr) {
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    HANDLE tok = nullptr;
    bool higher = false;
    if (OpenProcessToken(proc, TOKEN_QUERY, &tok)) {
        bool target_ok = false;
        const uint32_t target_rid = query_token_integrity_rid(tok, &target_ok);
        const bool target_ui_access = query_token_ui_access(tok);
        if (target_ok) {
            if (self.has_ui_access && self.integrity_rid >= SECURITY_MANDATORY_MEDIUM_RID) {
                higher = (target_rid > SECURITY_MANDATORY_HIGH_RID);
            } else {
                higher = (target_rid > self.integrity_rid)
                    || (target_ui_access && !self.has_ui_access && target_rid >= self.integrity_rid);
            }
        }
        CloseHandle(tok);
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
        higher = true;
    }
    CloseHandle(proc);
    return higher;
}

bool is_foreground_uipi_blocked()
{
    const SelfPrivilegeInfo &self = self_privilege_info();
    if (self.integrity_rid >= SECURITY_MANDATORY_SYSTEM_RID) {
        return false;
    }
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_WRITEOBJECTS);
    if (input == nullptr) {
        if (GetLastError() == ERROR_ACCESS_DENIED) {
            return true;
        }
    } else {
        CloseDesktop(input);
    }
    const HWND fg = GetForegroundWindow();
    return fg != nullptr && is_window_elevated_above_self(fg);
}

namespace {

BOOL CALLBACK close_screensaver_window_proc(HWND hwnd, LPARAM lparam)
{
    auto *wpe_pids = reinterpret_cast<std::vector<DWORD> *>(lparam);
    wchar_t cls[128] = {};
    if (GetClassNameW(hwnd, cls, static_cast<int>(sizeof(cls) / sizeof(cls[0]))) > 0) {
        if (_wcsicmp(cls, L"IME") == 0 || _wcsicmp(cls, L"MSCTFIME UI") == 0) {
            return TRUE;
        }
        if (wpe_pids != nullptr && wcsstr(cls, L"WPEEventWindowSC") != nullptr) {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != 0) wpe_pids->push_back(pid);
        }
    }
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

bool ends_with_icase(const wchar_t *s, const wchar_t *suffix)
{
    const size_t slen = wcslen(s);
    const size_t suflen = wcslen(suffix);
    return slen >= suflen && _wcsicmp(s + (slen - suflen), suffix) == 0;
}

void dismiss_unsecured_screensaver_desktop()
{
    BOOL is_secure = FALSE;
    if (SystemParametersInfoW(SPI_GETSCREENSAVESECURE, 0, &is_secure, 0) && is_secure != FALSE) {
        return; // 带密码保护的屏保属于锁屏安全策略，绝不强行关闭（由 SYSTEM 服务切入登录桌面解锁）。
    }

    // 在独立短生命周期线程上切入 Screen-saver 桌面发送输入与关闭消息，不污染采集/控制主线程的桌面绑定。
    std::thread([] {
        HDESK saver = OpenDesktopW(L"Screen-saver", 0, FALSE,
                                   DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_ENUMERATE
                                       | DESKTOP_JOURNALPLAYBACK | DESKTOP_SWITCHDESKTOP);
        if (saver == nullptr) {
            saver = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_ENUMERATE);
        }
        std::vector<DWORD> wpe_pids;
        if (saver != nullptr) {
            if (SetThreadDesktop(saver)) {
                INPUT moves[2] = {};
                moves[0].type = INPUT_MOUSE;
                moves[0].mi.dwFlags = MOUSEEVENTF_MOVE;
                moves[0].mi.dx = 1;
                moves[0].mi.dy = 0;
                moves[1].type = INPUT_MOUSE;
                moves[1].mi.dwFlags = MOUSEEVENTF_MOVE;
                moves[1].mi.dx = -1;
                moves[1].mi.dy = 0;
                SendInput(2, moves, sizeof(INPUT));
            }
            EnumDesktopWindows(saver, &close_screensaver_window_proc, reinterpret_cast<LPARAM>(&wpe_pids));
            CloseDesktop(saver);
        }

        Sleep(120);
        if (_stricmp(current_input_desktop_name().c_str(), "Screen-saver") != 0) {
            return;
        }

        // 若无密码屏保进程（如 *.scr 或 Wallpaper Engine 屏保桥接窗口宿主）未响应 WM_CLOSE 仍占用 Screen-saver 桌面，安全清理屏保宿主。
        for (DWORD pid : wpe_pids) {
            if (HANDLE proc = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                TerminateProcess(proc, 0);
                CloseHandle(proc);
            }
        }
        HDESK check = OpenDesktopW(L"Screen-saver", 0, FALSE, DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
        if (check != nullptr) {
            EnumDesktopWindows(
                check,
                [](HWND hwnd, LPARAM) -> BOOL {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid != 0 && pid != GetCurrentProcessId()) {
                        if (HANDLE proc = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                            wchar_t path[MAX_PATH] = {};
                            DWORD sz = MAX_PATH;
                            if (QueryFullProcessImageNameW(proc, 0, path, &sz) && ends_with_icase(path, L".scr")) {
                                TerminateProcess(proc, 0);
                            }
                            CloseHandle(proc);
                        }
                    }
                    return TRUE;
                },
                0);
            CloseDesktop(check);
        }
    }).join();
}

} // namespace

void wake_display_for_remote_session()
{
    SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

    // 零位移鼠标唤醒事件：点亮 DPMS 休眠显示器并重置系统屏保空闲计时，不改变当前光标像素坐标。
    INPUT wake{};
    wake.type = INPUT_MOUSE;
    wake.mi.dwFlags = MOUSEEVENTF_MOVE;
    wake.mi.dx = 0;
    wake.mi.dy = 0;
    SendInput(1, &wake, sizeof(wake));

    if (_stricmp(current_input_desktop_name().c_str(), "Screen-saver") == 0) {
        dismiss_unsecured_screensaver_desktop();
    }
}

} // namespace pf::win
