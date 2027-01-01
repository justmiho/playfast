#include "desktop_util.h"

#include <wtsapi32.h>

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

bool is_current_session_locked()
{
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer, &bytes)
        || buffer == nullptr) {
        return false;
    }
    bool locked = false;
    if (bytes >= sizeof(WTSINFOEXW)) {
        const auto *info = reinterpret_cast<const WTSINFOEXW *>(buffer);
        if (info->Level == 1) {
            locked = (info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK);
        }
    }
    WTSFreeMemory(buffer);
    return locked;
}

bool send_sas_to_session()
{
    using SendSASFn = VOID(WINAPI *)(BOOL);
    HMODULE sas_mod = LoadLibraryExW(L"sas.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (sas_mod == nullptr) {
        return false;
    }
    const auto fn = reinterpret_cast<SendSASFn>(GetProcAddress(sas_mod, "SendSAS"));
    bool ok = false;
    if (fn != nullptr) {
        fn(FALSE);
        ok = true;
    }
    FreeLibrary(sas_mod);
    return ok;
}

namespace {

constexpr ULONG_PTR kUnlockInjectedTag = 0x5046494Eul; // 与 WinInputInjector::kInjectedInputTag 保持一致

bool is_thread_on_winlogon_desktop()
{
    return _stricmp(current_thread_desktop_name().c_str(), "Winlogon") == 0;
}

bool send_vk_tap(WORD vk, bool extended = false)
{
    INPUT seq[2]{};
    seq[0].type = INPUT_KEYBOARD;
    seq[0].ki.wVk = vk;
    seq[0].ki.dwFlags = extended ? KEYEVENTF_EXTENDEDKEY : 0u;
    seq[0].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[1].type = INPUT_KEYBOARD;
    seq[1].ki.wVk = vk;
    seq[1].ki.dwFlags = KEYEVENTF_KEYUP | (extended ? KEYEVENTF_EXTENDEDKEY : 0u);
    seq[1].ki.dwExtraInfo = kUnlockInjectedTag;

    return SendInput(2, seq, sizeof(INPUT)) == 2;
}

bool send_ctrl_a_backspace()
{
    INPUT seq[6]{};
    seq[0].type = INPUT_KEYBOARD;
    seq[0].ki.wVk = VK_CONTROL;
    seq[0].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[1].type = INPUT_KEYBOARD;
    seq[1].ki.wVk = 'A';
    seq[1].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[2].type = INPUT_KEYBOARD;
    seq[2].ki.wVk = 'A';
    seq[2].ki.dwFlags = KEYEVENTF_KEYUP;
    seq[2].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[3].type = INPUT_KEYBOARD;
    seq[3].ki.wVk = VK_CONTROL;
    seq[3].ki.dwFlags = KEYEVENTF_KEYUP;
    seq[3].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[4].type = INPUT_KEYBOARD;
    seq[4].ki.wVk = VK_BACK;
    seq[4].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[5].type = INPUT_KEYBOARD;
    seq[5].ki.wVk = VK_BACK;
    seq[5].ki.dwFlags = KEYEVENTF_KEYUP;
    seq[5].ki.dwExtraInfo = kUnlockInjectedTag;

    return SendInput(6, seq, sizeof(INPUT)) == 6;
}

bool send_unicode_char(wchar_t ch)
{
    INPUT seq[2]{};
    seq[0].type = INPUT_KEYBOARD;
    seq[0].ki.wScan = static_cast<WORD>(ch);
    seq[0].ki.dwFlags = KEYEVENTF_UNICODE;
    seq[0].ki.dwExtraInfo = kUnlockInjectedTag;

    seq[1].type = INPUT_KEYBOARD;
    seq[1].ki.wScan = static_cast<WORD>(ch);
    seq[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    seq[1].ki.dwExtraInfo = kUnlockInjectedTag;

    return SendInput(2, seq, sizeof(INPUT)) == 2;
}

void wipe_std_string(std::string &s)
{
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size());
        s.clear();
    }
}

void wipe_std_wstring(std::wstring &s)
{
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t));
        s.clear();
    }
}

} // namespace

LockScreenUnlockOutcome perform_lock_screen_unlock(pf_unlock_kind kind, std::string &secret_utf8, bool send_sas,
                                                   const std::function<bool()> &should_cancel)
{
    struct StringWipeGuard {
        std::string &str;
        ~StringWipeGuard() { wipe_std_string(str); }
    } utf8_guard{secret_utf8};

    auto is_cancelled = [&]() -> bool {
        return should_cancel && should_cancel();
    };
    auto sleep_cancelable = [&](DWORD total_ms) -> bool {
        DWORD elapsed = 0;
        while (elapsed < total_ms) {
            if (is_cancelled()) {
                return false;
            }
            const DWORD remain = total_ms - elapsed;
            const DWORD step = remain < 50u ? remain : 50u;
            Sleep(step);
            elapsed += step;
        }
        return !is_cancelled();
    };

    if (is_cancelled()) {
        return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
    }

    if (!is_current_session_locked()) {
        return {PF_UNLOCK_STATUS_NOT_LOCKED, "session is not locked"};
    }

    for (unsigned char c : secret_utf8) {
        if (c < 0x20u || c == 0x7Fu) {
            return {PF_UNLOCK_STATUS_FAILED, "unlock credential contains control characters"};
        }
    }

    std::wstring wide;
    struct WStringWipeGuard {
        std::wstring &str;
        ~WStringWipeGuard() { wipe_std_wstring(str); }
    } wide_guard{wide};

    if (!secret_utf8.empty()) {
        const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, secret_utf8.data(),
                                               static_cast<int>(secret_utf8.size()), nullptr, 0);
        if (needed <= 0) {
            return {PF_UNLOCK_STATUS_FAILED, "invalid UTF-8 unlock credential"};
        }
        wide.resize(static_cast<size_t>(needed), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, secret_utf8.data(),
                                static_cast<int>(secret_utf8.size()), wide.data(), needed)
            <= 0) {
            return {PF_UNLOCK_STATUS_FAILED, "invalid UTF-8 unlock credential"};
        }
    }
    wipe_std_string(secret_utf8);

    if (is_cancelled()) {
        return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
    }

    // 先切到当前输入桌面再唤醒息屏，唤醒后再次同步。
    sync_thread_to_input_desktop();
    wake_display_for_remote_session();
    sync_thread_to_input_desktop();

    if (send_sas) {
        if (!send_sas_to_session()) {
            return {PF_UNLOCK_STATUS_FAILED, "failed to send SAS"};
        }
        if (!sleep_cancelable(400)) {
            return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
        }
        sync_thread_to_input_desktop();
    }

    if (wide.empty()) {
        return send_sas ? LockScreenUnlockOutcome{PF_UNLOCK_STATUS_OK, "SAS sent"}
                        : LockScreenUnlockOutcome{PF_UNLOCK_STATUS_FAILED, "empty unlock credential"};
    }

    if (is_cancelled()) {
        return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
    }
    if (!is_current_session_locked()) {
        return {PF_UNLOCK_STATUS_OK, "unlocked"};
    }
    if (!is_thread_on_winlogon_desktop()) {
        sync_thread_to_input_desktop();
        if (!is_thread_on_winlogon_desktop()) {
            return {PF_UNLOCK_STATUS_FAILED, "thread desktop is not Winlogon"};
        }
    }

    // 轻触无字符修饰键（Left Ctrl）+ 滚轮上划以收起 Win10/11 锁屏壁纸幕布；
    // 若输入框已聚焦，这两个输入均不会向密码框写入任何字符。
    if (!send_vk_tap(VK_LCONTROL)) {
        return {PF_UNLOCK_STATUS_FAILED, "SendInput failed on Winlogon"};
    }
    INPUT wheel{};
    wheel.type = INPUT_MOUSE;
    wheel.mi.dwFlags = MOUSEEVENTF_WHEEL;
    wheel.mi.mouseData = static_cast<DWORD>(WHEEL_DELTA);
    wheel.mi.dwExtraInfo = kUnlockInjectedTag;
    SendInput(1, &wheel, sizeof(INPUT));

    if (!sleep_cancelable(480)) {
        return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
    }
    if (!is_current_session_locked()) {
        return {PF_UNLOCK_STATUS_OK, "unlocked"};
    }
    sync_thread_to_input_desktop();
    if (!is_thread_on_winlogon_desktop()) {
        return {PF_UNLOCK_STATUS_FAILED, "thread desktop left Winlogon before credential input"};
    }

    // 清空输入框可能残留的误触字符后，以 KEYEVENTF_UNICODE 逐字注入（免疫 CapsLock / 输入法 / 键盘布局）。
    if (!send_ctrl_a_backspace()) {
        return {PF_UNLOCK_STATUS_FAILED, "SendInput failed clearing unlock field"};
    }
    if (!sleep_cancelable(80)) {
        return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
    }

    for (const wchar_t ch : wide) {
        if (is_cancelled()) {
            return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
        }
        if (!is_current_session_locked()) {
            break;
        }
        if (!is_thread_on_winlogon_desktop()) {
            sync_thread_to_input_desktop();
            if (!is_thread_on_winlogon_desktop()) {
                return {PF_UNLOCK_STATUS_FAILED, "thread desktop left Winlogon during credential input"};
            }
        }
        if (!send_unicode_char(ch)) {
            return {PF_UNLOCK_STATUS_FAILED, "SendInput failed typing unlock credential"};
        }
        if (!sleep_cancelable(18)) {
            return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
        }
    }
    wipe_std_wstring(wide);

    if (kind == PF_UNLOCK_PASSWORD && is_current_session_locked()) {
        if (!sleep_cancelable(60)) {
            return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
        }
        if (is_current_session_locked()) {
            if (!is_thread_on_winlogon_desktop()) {
                sync_thread_to_input_desktop();
            }
            if (!is_thread_on_winlogon_desktop()) {
                return {PF_UNLOCK_STATUS_FAILED, "thread desktop left Winlogon before submit"};
            }
            if (!send_vk_tap(VK_RETURN)) {
                return {PF_UNLOCK_STATUS_FAILED, "SendInput failed submitting unlock credential"};
            }
        }
    } else if (kind == PF_UNLOCK_PIN && is_current_session_locked()) {
        // Windows Hello numeric PINs normally auto-submit; give it 450 ms first, then tap Enter once if still locked
        // (covers alphanumeric PINs, enterprise policies, or non-matching PIN lengths).
        for (int i = 0; i < 3; ++i) {
            if (!sleep_cancelable(150)) {
                return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
            }
            if (!is_current_session_locked()) {
                return {PF_UNLOCK_STATUS_OK, "unlocked"};
            }
        }
        sync_thread_to_input_desktop();
        if (!is_thread_on_winlogon_desktop()) {
            return {PF_UNLOCK_STATUS_FAILED, "thread desktop left Winlogon before PIN submit"};
        }
        if (!send_vk_tap(VK_RETURN)) {
            return {PF_UNLOCK_STATUS_FAILED, "SendInput failed submitting PIN credential"};
        }
    }

    // 等待最多 3.6 秒观察会话是否切回解锁状态（WTS_SESSIONSTATE_UNLOCK）。
    for (int i = 0; i < 24; ++i) {
        if (!sleep_cancelable(150)) {
            return {PF_UNLOCK_STATUS_FAILED, "cancelled"};
        }
        if (!is_current_session_locked()) {
            return {PF_UNLOCK_STATUS_OK, "unlocked"};
        }
    }
    return {PF_UNLOCK_STATUS_FAILED, "session remained locked"};
}

} // namespace pf::win
