// playfast 跨平台统一单入口启动器。
//
// 用户面向的唯一可执行文件：
//   playfast                  打开主界面（自动进入本机可被控模式，并可连接控制远端）
//   playfast host [args...]   以独立被控端角色运行（仅加载 playfast_host，不加载 Qt/SDL）
//   playfast session [args..] 以独立控制会话角色运行（仅加载 playfast_session，不加载 Qt）
//   playfast service [args..] 管理或运行 Windows SYSTEM 服务
//   playfast server [args...] 启动独立的信令与 UDP 中继服务器

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
#  include <tlhelp32.h>
#  include <winsvc.h>
#else
#  include <dlfcn.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#endif

namespace {

using RoleEntryFn = int (*)(int argc, char *argv[]);

enum class Role {
    Ui,
    Host,
    Session,
    Service,
    Server,
    Help,
    Version,
    Unknown,
};

void print_help()
{
    std::fprintf(stderr,
                 "playfast %s - low-latency hardware-accelerated remote desktop\n"
                 "\n"
                 "usage:\n"
                 "  playfast                    Launch desktop UI (auto-starts local host + remote control)\n"
                 "  playfast host [options]     Run as remote desktop host (no Qt/SDL loaded)\n"
                 "  playfast session [options]  Open a remote control session window (SDL3 + hardware decode)\n"
                 "  playfast service [options]  Manage / run Windows SYSTEM background service\n"
                 "  playfast server [options]   Run standalone signaling & 4B UDP relay server (playfast-server)\n"
                 "  playfast --version          Show version\n"
                 "  playfast --help             Show this help\n"
                 "\n"
                 "Run 'playfast host --help', 'playfast session --help', 'playfast service --help', or 'playfast server --help' for details.\n",
                 PF_VERSION_STRING);
    std::fflush(stderr);
}

#if defined(_WIN32)

std::string wide_to_utf8(const wchar_t *wide)
{
    if (wide == nullptr || *wide == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string &utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (needed <= 1) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, out.data(), needed);
    return out;
}

void enable_per_monitor_dpi_awareness()
{
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI *)(DPI_AWARENESS_CONTEXT);
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
        const auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn != nullptr) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
    }
}

bool std_handle_attached(DWORD std_id)
{
    const HANDLE handle = GetStdHandle(std_id);
    return handle != nullptr && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

void attach_parent_console_if_needed(bool share_console)
{
    const bool has_out = std_handle_attached(STD_OUTPUT_HANDLE);
    const bool has_err = std_handle_attached(STD_ERROR_HANDLE);
    const bool has_in = std_handle_attached(STD_INPUT_HANDLE);
    if (has_out && has_err && !share_console) {
        return;
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
        return;
    }
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    FILE *dummy = nullptr;
    if (!has_out) {
        freopen_s(&dummy, "CONOUT$", "w", stdout);
    }
    if (!has_err) {
        freopen_s(&dummy, "CONOUT$", "w", stderr);
    }
    if (!has_in) {
        freopen_s(&dummy, "CONIN$", "r", stdin);
    }
}

std::filesystem::path executable_dir()
{
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

std::string format_win32_error(DWORD code)
{
    wchar_t *msg = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::string text;
    if (len > 0 && msg != nullptr) {
        text = wide_to_utf8(msg);
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
            text.pop_back();
        }
    }
    if (msg != nullptr) {
        LocalFree(msg);
    }
    return text.empty() ? ("Win32 error " + std::to_string(code)) : text;
}

RoleEntryFn load_role_entry(const char *module_base, const char *symbol_name, std::string &error)
{
    const std::filesystem::path dir = executable_dir();
    const std::filesystem::path dll_path = dir / (std::string(module_base) + ".dll");
    const HMODULE mod = LoadLibraryW(dll_path.c_str());
    if (mod == nullptr) {
        const DWORD err = GetLastError();
        error = "failed to load " + wide_to_utf8(dll_path.c_str()) + ": " + format_win32_error(err);
        return nullptr;
    }
    const auto fn = reinterpret_cast<RoleEntryFn>(GetProcAddress(mod, symbol_name));
    if (fn == nullptr) {
        const DWORD err = GetLastError();
        error = "missing entry " + std::string(symbol_name) + " in " + wide_to_utf8(dll_path.c_str()) + ": "
            + format_win32_error(err);
        return nullptr;
    }
    return fn;
}

void report_launch_failure(Role role, const std::string &message)
{
    std::fprintf(stderr, "playfast: %s\n", message.c_str());
    std::fflush(stderr);
    if (role == Role::Ui && !std_handle_attached(STD_ERROR_HANDLE)) {
        const std::wstring wmsg = utf8_to_wide(message);
        MessageBoxW(nullptr, wmsg.c_str(), L"playfast", MB_OK | MB_ICONERROR);
    }
}

void append_quoted_argument(std::wstring &line, std::wstring_view arg)
{
    line += L" \"";
    size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        // Backslashes only need doubling before a quote (including the closing one).
        line.append(c == L'"' ? 2 * backslashes + 1 : backslashes, L'\\');
        line += c;
        backslashes = 0;
    }
    line.append(2 * backslashes, L'\\');
    line += L'"';
}

BOOL WINAPI wait_for_server_on_ctrl_c(DWORD event)
{
    // The server receives the same Ctrl+C and handles SIGINT for a clean shutdown.
    return event == CTRL_C_EVENT;
}

int launch_server(int argc, char *argv[])
{
    const auto fail = [](const char *message) {
        const DWORD error = GetLastError();
        report_launch_failure(Role::Server, std::string(message) + ": " + format_win32_error(error));
        return 1;
    };
    const std::filesystem::path exe_path = executable_dir() / L"playfast-server.exe";
    std::wstring cmdline = L"\"" + exe_path.wstring() + L"\"";
    for (int i = 2; i < argc; ++i) {
        append_quoted_argument(cmdline, utf8_to_wide(argv[i]));
    }

    // Assign atomically at process creation so even a killed launcher leaves no orphan.
    std::unique_ptr<void, decltype(&CloseHandle)> job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return fail("failed to configure server job");
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!size || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
        return fail("failed to initialize server attributes");
    }
    const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
        attributes(si.lpAttributeList, DeleteProcThreadAttributeList);
    HANDLE job_handle = job.get();
    if (!UpdateProcThreadAttribute(attributes.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                   &job_handle, sizeof(job_handle), nullptr, nullptr)) {
        return fail("failed to attach server job");
    }

    DWORD flags = EXTENDED_STARTUPINFO_PRESENT;
    if (std_handle_attached(STD_OUTPUT_HANDLE) || std_handle_attached(STD_ERROR_HANDLE)) {
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.StartupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.StartupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        if (GetConsoleCP() == 0) {
            flags |= CREATE_NO_WINDOW;
        }
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe_path.c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr,
                        &si.StartupInfo, &pi)) {
        return fail("failed to launch playfast-server.exe");
    }
    CloseHandle(pi.hThread);
    SetConsoleCtrlHandler(wait_for_server_on_ctrl_c, TRUE);
    DWORD exit_code = 1;
    const bool ok = WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0
        && GetExitCodeProcess(pi.hProcess, &exit_code);
    const int result = ok ? static_cast<int>(exit_code) : fail("failed to wait for playfast-server.exe");
    SetConsoleCtrlHandler(wait_for_server_on_ctrl_c, FALSE);
    CloseHandle(pi.hProcess);
    return result;
}

namespace fs = std::filesystem;

constexpr const wchar_t *kWindowsServiceName = L"PlayfastService";
constexpr const wchar_t *kPortableFilesInventory = L".playfast_portable_files";
constexpr const wchar_t *kTrayWindowClassName = L"PlayfastTrayMessageWindowClass";

std::wstring normalize_lower_path(const fs::path &p)
{
    if (p.empty()) {
        return {};
    }
    std::error_code ec;
    fs::path norm = fs::weakly_canonical(p, ec);
    if (ec || norm.empty()) {
        norm = p.lexically_normal();
    }
    std::wstring out = norm.wstring();
    for (wchar_t &c : out) {
        if (c == L'/') {
            c = L'\\';
        }
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return out;
}

std::wstring normalize_lower_dir_prefix(const fs::path &p)
{
    std::wstring out = normalize_lower_path(p);
    if (!out.empty() && out.back() != L'\\') {
        out.push_back(L'\\');
    }
    return out;
}

std::wstring quote_win_arg(const std::wstring &arg)
{
    std::wstring out = L"\"";
    out += arg;
    if (!out.empty() && out.back() == L'\\') {
        out.push_back(L'\\');
    }
    out.push_back(L'"');
    return out;
}

bool is_process_elevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token)) {
        return false;
    }

    bool elevated = false;
    TOKEN_ELEVATION elev{};
    DWORD ret_len = 0;
    if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &ret_len) && elev.TokenIsElevated != 0) {
        alignas(TOKEN_MANDATORY_LABEL) unsigned char il_buf[256]{};
        DWORD il_len = sizeof(il_buf);
        if (GetTokenInformation(token, TokenIntegrityLevel, il_buf, il_len, &il_len)
            && il_len >= sizeof(TOKEN_MANDATORY_LABEL)) {
            const auto *tml = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(il_buf);
            if (tml->Label.Sid != nullptr && IsValidSid(tml->Label.Sid)) {
                const PUCHAR sub_count_ptr = GetSidSubAuthorityCount(tml->Label.Sid);
                if (sub_count_ptr != nullptr && *sub_count_ptr > 0) {
                    const DWORD il_rid = *GetSidSubAuthority(tml->Label.Sid, static_cast<DWORD>(*sub_count_ptr - 1));
                    if (il_rid >= SECURITY_MANDATORY_HIGH_RID) {
                        HANDLE imp_token = nullptr;
                        if (DuplicateToken(token, SecurityImpersonation, &imp_token)) {
                            SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
                            PSID admin_sid = nullptr;
                            BOOL is_admin = FALSE;
                            if (AllocateAndInitializeSid(&nt_authority,
                                                         2,
                                                         SECURITY_BUILTIN_DOMAIN_RID,
                                                         DOMAIN_ALIAS_RID_ADMINS,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         0,
                                                         &admin_sid)) {
                                if (CheckTokenMembership(imp_token, admin_sid, &is_admin) && is_admin != FALSE) {
                                    elevated = true;
                                }
                                FreeSid(admin_sid);
                            }
                            CloseHandle(imp_token);
                        }
                    }
                }
            }
        }
    }

    CloseHandle(token);
    return elevated;
}

void clear_readonly_recursive(const fs::path &root)
{
    std::error_code ec;
    const DWORD root_attr = GetFileAttributesW(root.c_str());
    if (root_attr != INVALID_FILE_ATTRIBUTES && (root_attr & FILE_ATTRIBUTE_READONLY) != 0) {
        SetFileAttributesW(root.c_str(), root_attr & ~FILE_ATTRIBUTE_READONLY);
    }
    if (!fs::is_directory(root, ec)) {
        return;
    }
    for (const fs::directory_entry &de : fs::recursive_directory_iterator(root, ec)) {
        const DWORD attr = GetFileAttributesW(de.path().c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(de.path().c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
        }
    }
}

void perform_post_update_cleanup(fs::path cleanup_dir, DWORD wait_pid)
{
    if (wait_pid != 0 && wait_pid != GetCurrentProcessId()) {
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, wait_pid); h != nullptr) {
            WaitForSingleObject(h, 15000);
            CloseHandle(h);
        }
    }
    if (cleanup_dir.empty()) {
        return;
    }
    const fs::path norm = cleanup_dir.lexically_normal();
    if (!norm.is_absolute() || !norm.has_parent_path() || norm == norm.root_path()) {
        return;
    }
    const std::wstring clean_key = normalize_lower_path(norm);
    const std::wstring app_key = normalize_lower_path(executable_dir());
    if (clean_key.empty() || (!app_key.empty() && clean_key == app_key)) {
        return;
    }
    std::error_code ec;
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (!fs::exists(norm, ec)) {
            break;
        }
        clear_readonly_recursive(norm);
        fs::remove_all(norm, ec);
        if (!fs::exists(norm, ec)) {
            break;
        }
        Sleep(150);
    }
}

bool is_safe_portable_rel_path(std::string_view rel)
{
    if (rel.empty() || rel.size() > 1024) {
        return false;
    }
    if (rel.front() == '/' || rel.front() == '\\') {
        return false;
    }
    size_t seg_start = 0;
    for (size_t i = 0; i <= rel.size(); ++i) {
        const char ch = (i < rel.size()) ? rel[i] : '/';
        if (ch == '\0' || ch == ':') {
            return false;
        }
        if (ch == '/' || ch == '\\') {
            const std::string_view seg = rel.substr(seg_start, i - seg_start);
            if (seg.empty() || seg == "." || seg == "..") {
                return false;
            }
            seg_start = i + 1;
        }
    }
    return true;
}

std::wstring normalize_rel_key(std::string_view utf8_rel)
{
    std::wstring w = utf8_to_wide(std::string(utf8_rel));
    for (wchar_t &c : w) {
        if (c == L'/') {
            c = L'\\';
        }
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return w;
}

bool stop_service_if_in_target_dir(const std::wstring &target_prefix_lower)
{
    if (target_prefix_lower.empty()) {
        return false;
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return false;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG | SERVICE_STOP);
    if (svc == nullptr) {
        CloseServiceHandle(scm);
        return false;
    }

    bool stopped_running_service = false;
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
        && ssp.dwCurrentState != SERVICE_STOPPED) {
        DWORD cfg_bytes = 0;
        QueryServiceConfigW(svc, nullptr, 0, &cfg_bytes);
        if (cfg_bytes > 0) {
            std::vector<unsigned char> buf(cfg_bytes);
            auto *cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(buf.data());
            if (QueryServiceConfigW(svc, cfg, cfg_bytes, &cfg_bytes) && cfg->lpBinaryPathName != nullptr) {
                std::wstring bin = cfg->lpBinaryPathName;
                if (!bin.empty() && bin.front() == L'"') {
                    bin.erase(bin.begin());
                }
                for (wchar_t &c : bin) {
                    if (c == L'/') {
                        c = L'\\';
                    }
                    c = static_cast<wchar_t>(std::towlower(c));
                }
                if (bin.size() > target_prefix_lower.size()
                    && bin.compare(0, target_prefix_lower.size(), target_prefix_lower) == 0) {
                    SERVICE_STATUS st{};
                    ControlService(svc, SERVICE_CONTROL_STOP, &st);
                    stopped_running_service = true;
                    for (int i = 0; i < 40; ++i) {
                        if (!QueryServiceStatusEx(
                                svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
                            || ssp.dwCurrentState == SERVICE_STOPPED) {
                            break;
                        }
                        Sleep(150);
                    }
                }
            }
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return stopped_running_service;
}

void start_playfast_service_best_effort()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return;
    }
    if (SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_START); svc != nullptr) {
        StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

struct CloseTargetWindowsCtx {
    const std::set<DWORD> *pids = nullptr;
};

BOOL CALLBACK post_close_target_windows_proc(HWND hwnd, LPARAM lp)
{
    const auto *ctx = reinterpret_cast<const CloseTargetWindowsCtx *>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (ctx->pids != nullptr && ctx->pids->count(pid) != 0) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

void close_processes_in_target_dir(const std::wstring &target_prefix_lower)
{
    if (target_prefix_lower.empty()) {
        return;
    }
    auto find_pids = [&]() -> std::vector<DWORD> {
        std::vector<DWORD> out;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) {
            return out;
        }
        const DWORD self_pid = GetCurrentProcessId();
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == 0 || pe.th32ProcessID == self_pid) {
                    continue;
                }
                HANDLE q = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (q == nullptr) {
                    continue;
                }
                DWORD code = 0;
                if (GetExitCodeProcess(q, &code) && code == STILL_ACTIVE) {
                    wchar_t img[2048]{};
                    DWORD len = static_cast<DWORD>(std::size(img));
                    if (QueryFullProcessImageNameW(q, 0, img, &len) && len > 0) {
                        std::wstring lower(img, len);
                        for (wchar_t &c : lower) {
                            if (c == L'/') {
                                c = L'\\';
                            }
                            c = static_cast<wchar_t>(std::towlower(c));
                        }
                        if (lower.size() > target_prefix_lower.size()
                            && lower.compare(0, target_prefix_lower.size(), target_prefix_lower) == 0) {
                            out.push_back(pe.th32ProcessID);
                        }
                    }
                }
                CloseHandle(q);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        return out;
    };

    const std::vector<DWORD> initial = find_pids();
    if (initial.empty()) {
        return;
    }
    const std::set<DWORD> pid_set(initial.begin(), initial.end());
    HWND tray_hwnd = nullptr;
    while ((tray_hwnd = FindWindowExW(nullptr, tray_hwnd, kTrayWindowClassName, nullptr)) != nullptr) {
        DWORD wnd_pid = 0;
        GetWindowThreadProcessId(tray_hwnd, &wnd_pid);
        if (pid_set.count(wnd_pid) != 0) {
            PostMessageW(tray_hwnd, WM_CLOSE, 0, 0);
        }
    }
    CloseTargetWindowsCtx ctx{&pid_set};
    EnumWindows(&post_close_target_windows_proc, reinterpret_cast<LPARAM>(&ctx));

    for (int i = 0; i < 8; ++i) {
        Sleep(60);
        if (find_pids().empty()) {
            return;
        }
    }
    const std::vector<DWORD> rem = find_pids();
    std::vector<HANDLE> handles;
    for (DWORD pid : rem) {
        if (HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid); p != nullptr) {
            TerminateProcess(p, 0);
            handles.push_back(p);
        }
    }
    for (HANDLE p : handles) {
        WaitForSingleObject(p, 2500);
        CloseHandle(p);
    }
}

bool move_file_with_retry(const fs::path &src, const fs::path &dst, DWORD *out_err = nullptr)
{
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
    }
    DWORD last_err = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 12; ++attempt) {
        const DWORD attrs = GetFileAttributesW(dst.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(dst.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            if (out_err != nullptr) {
                *out_err = ERROR_SUCCESS;
            }
            return true;
        }
        last_err = GetLastError();
        if (last_err != ERROR_SHARING_VIOLATION && last_err != ERROR_LOCK_VIOLATION && last_err != ERROR_ACCESS_DENIED) {
            break;
        }
        Sleep(150);
    }
    if (out_err != nullptr) {
        *out_err = last_err;
    }
    return false;
}

void launch_app_de_elevated(const fs::path &exe_path, const std::wstring &extra_args, const fs::path &work_dir)
{
    std::error_code ec;
    if (!fs::is_regular_file(exe_path, ec)) {
        return;
    }
    std::wstring cmd = quote_win_arg(exe_path.wstring());
    if (!extra_args.empty()) {
        cmd += L" ";
        cmd += extra_args;
    }
    const std::wstring work_w = work_dir.wstring();

    if (is_process_elevated()) {
        HWND shell_wnd = GetShellWindow();
        DWORD shell_pid = 0;
        if (shell_wnd != nullptr) {
            GetWindowThreadProcessId(shell_wnd, &shell_pid);
        }
        if (shell_pid != 0 && shell_pid != GetCurrentProcessId()) {
            if (HANDLE shell_proc = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, shell_pid); shell_proc != nullptr) {
                HANDLE shell_tok = nullptr;
                if (OpenProcessToken(shell_proc, TOKEN_DUPLICATE, &shell_tok)) {
                    HANDLE primary_tok = nullptr;
                    if (DuplicateTokenEx(shell_tok,
                                         TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY
                                             | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                                         nullptr,
                                         SecurityImpersonation,
                                         TokenPrimary,
                                         &primary_tok)) {
                        HANDLE self_tok = nullptr;
                        if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &self_tok)) {
                            LUID luid{};
                            if (LookupPrivilegeValueW(nullptr, L"SeImpersonatePrivilege", &luid)) {
                                TOKEN_PRIVILEGES tp{};
                                tp.PrivilegeCount = 1;
                                tp.Privileges[0].Luid = luid;
                                tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                                AdjustTokenPrivileges(self_tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
                            }
                            CloseHandle(self_tok);
                        }
                        std::wstring cmd_copy = cmd;
                        STARTUPINFOW si{};
                        si.cb = sizeof(si);
                        PROCESS_INFORMATION pi{};
                        if (CreateProcessWithTokenW(primary_tok,
                                                    0,
                                                    exe_path.c_str(),
                                                    cmd_copy.data(),
                                                    0,
                                                    nullptr,
                                                    work_w.empty() ? nullptr : work_w.c_str(),
                                                    &si,
                                                    &pi)) {
                            CloseHandle(pi.hThread);
                            CloseHandle(pi.hProcess);
                            CloseHandle(primary_tok);
                            CloseHandle(shell_tok);
                            CloseHandle(shell_proc);
                            return;
                        }
                        CloseHandle(primary_tok);
                    }
                    CloseHandle(shell_tok);
                }
                CloseHandle(shell_proc);
            }
        }
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe_path.c_str(),
                       cmd.data(),
                       nullptr,
                       nullptr,
                       FALSE,
                       0,
                       nullptr,
                       work_w.empty() ? nullptr : work_w.c_str(),
                       &si,
                       &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void schedule_staging_self_delete(const fs::path &staging_dir, const fs::path &protected_target_dir)
{
    if (staging_dir.empty()) {
        return;
    }
    const fs::path norm = staging_dir.lexically_normal();
    if (!norm.is_absolute() || !norm.has_parent_path() || norm == norm.root_path()) {
        return;
    }
    const std::wstring clean_key = normalize_lower_path(norm);
    const std::wstring target_key = normalize_lower_path(protected_target_dir);
    if (clean_key.empty() || (!target_key.empty() && clean_key == target_key)) {
        return;
    }

    wchar_t temp_dir[MAX_PATH + 1]{};
    if (GetTempPathW(MAX_PATH, temp_dir) > 0) {
        SetCurrentDirectoryW(temp_dir);
    }
    wchar_t comspec[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH) == 0) {
        wcscpy_s(comspec, L"C:\\Windows\\System32\\cmd.exe");
    }
    std::wstring cmd = L"\"";
    cmd += comspec;
    cmd += L"\" /d /c \"ping -n 2 127.0.0.1 >nul & rmdir /s /q ";
    cmd += quote_win_arg(norm.wstring());
    cmd += L" >nul 2>nul\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(comspec,
                       cmd.data(),
                       nullptr,
                       nullptr,
                       FALSE,
                       CREATE_NO_WINDOW,
                       nullptr,
                       temp_dir[0] != L'\0' ? temp_dir : nullptr,
                       &si,
                       &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

int run_portable_update(int argc, char *argv[])
{
    fs::path source_dir;
    fs::path target_dir;
    fs::path staging_dir;
    DWORD wait_pid = 0;
    bool relaunch = false;
    bool no_ui = false;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i] != nullptr ? argv[i] : "";
        if (arg == "--source" && i + 1 < argc) {
            source_dir = fs::path(utf8_to_wide(argv[++i])).lexically_normal();
        } else if (arg == "--target" && i + 1 < argc) {
            target_dir = fs::path(utf8_to_wide(argv[++i])).lexically_normal();
        } else if (arg == "--staging" && i + 1 < argc) {
            staging_dir = fs::path(utf8_to_wide(argv[++i])).lexically_normal();
        } else if (arg == "--wait-pid" && i + 1 < argc) {
            wait_pid = static_cast<DWORD>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--relaunch") {
            relaunch = true;
        } else if (arg == "--no-ui") {
            no_ui = true;
        }
    }

    wchar_t temp_dir[MAX_PATH + 1]{};
    if (GetTempPathW(MAX_PATH, temp_dir) > 0) {
        SetCurrentDirectoryW(temp_dir);
    }

    std::error_code ec;
    if (source_dir.empty() || target_dir.empty() || !fs::is_directory(source_dir, ec)
        || !target_dir.is_absolute() || target_dir == target_dir.root_path()) {
        if (relaunch && !target_dir.empty() && target_dir.is_absolute() && target_dir != target_dir.root_path()) {
            std::error_code exe_ec;
            if (fs::is_regular_file(target_dir / L"playfast.exe", exe_ec)) {
                std::wstring relaunch_args;
                if (!staging_dir.empty()) {
                    relaunch_args = L"--cleanup-update-dir " + quote_win_arg(staging_dir.wstring())
                        + L" --cleanup-wait-pid " + std::to_wstring(GetCurrentProcessId());
                }
                launch_app_de_elevated(target_dir / L"playfast.exe", relaunch_args, target_dir);
            }
        }
        schedule_staging_self_delete(staging_dir, target_dir);
        return 2;
    }

    if (wait_pid != 0 && wait_pid != GetCurrentProcessId()) {
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, wait_pid); h != nullptr) {
            WaitForSingleObject(h, 10000);
            CloseHandle(h);
        }
    }

    const std::wstring target_prefix = normalize_lower_dir_prefix(target_dir);
    const bool service_was_running = stop_service_if_in_target_dir(target_prefix);
    close_processes_in_target_dir(target_prefix);

    const auto finish_failed_update = [&](const std::wstring &reason, bool rolled_back, bool keep_backup_dir = false) {
        if (service_was_running) {
            start_playfast_service_best_effort();
        }
        std::error_code rec_ec;
        const bool existing_exe = fs::is_regular_file(target_dir / L"playfast.exe", rec_ec);
        if (relaunch) {
            if (existing_exe) {
                std::wstring relaunch_args;
                if (!staging_dir.empty() && !keep_backup_dir) {
                    relaunch_args = L"--cleanup-update-dir " + quote_win_arg(staging_dir.wstring())
                        + L" --cleanup-wait-pid " + std::to_wstring(GetCurrentProcessId());
                }
                launch_app_de_elevated(target_dir / L"playfast.exe", relaunch_args, target_dir);
            }
            if (!no_ui) {
                const std::wstring tail = rolled_back
                    ? (existing_exe
                           ? L"\n\n已自动回滚并重新启动原版 Playfast；请确认目录文件未被其他程序占用后重试。"
                           : L"\n\n已自动回滚旧版文件；请确认目录文件未被其他程序占用后重试。")
                    : (keep_backup_dir
                           ? L"\n\n部分旧文件恢复失败，已保留备份目录，请勿删除。"
                           : (existing_exe
                                  ? L"\n\n已重新启动原版 Playfast；请检查目录权限与磁盘空间后重试。"
                                  : L"\n\n请检查目录权限与磁盘空间后重试。"));
                const std::wstring msg = L"Playfast 便携版更新失败：" + reason + tail;
                MessageBoxW(nullptr, msg.c_str(), L"Playfast 更新失败", MB_OK | MB_ICONERROR | MB_TOPMOST);
            }
        }
        if (!keep_backup_dir) {
            schedule_staging_self_delete(staging_dir, target_dir);
        }
    };

    fs::create_directories(target_dir, ec);
    if (ec) {
        finish_failed_update(L"无法创建或访问目标目录。", false);
        return 2;
    }

    std::vector<std::string> old_entries;
    const fs::path inv_path = target_dir / kPortableFilesInventory;
    if (fs::is_regular_file(inv_path, ec)) {
        std::ifstream in(inv_path, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            if (is_safe_portable_rel_path(line)) {
                old_entries.push_back(std::move(line));
            }
        }
    }

    std::vector<std::string> new_rel_files;
    for (const fs::directory_entry &de : fs::recursive_directory_iterator(source_dir, ec)) {
        if (!de.is_regular_file(ec)) {
            continue;
        }
        const fs::path rel = fs::relative(de.path(), source_dir, ec);
        if (ec || rel.empty()) {
            continue;
        }
        const std::string rel_utf8 = wide_to_utf8(rel.generic_wstring().c_str());
        if (!is_safe_portable_rel_path(rel_utf8)) {
            continue;
        }
        const std::wstring key = normalize_rel_key(rel_utf8);
        if (key == L".playfast_manifest" || key == L"installed.marker" || key == L".playfast_portable_files") {
            continue;
        }
        new_rel_files.push_back(rel_utf8);
    }
    std::sort(new_rel_files.begin(), new_rel_files.end());

    if (new_rel_files.empty()) {
        finish_failed_update(L"解压后的更新包内未找到可替换的程序文件。", false);
        return 2;
    }

    const fs::path backup_dir = (!staging_dir.empty() ? staging_dir : fs::path(temp_dir)) / L"backup";
    fs::remove_all(backup_dir, ec);
    fs::create_directories(backup_dir, ec);

    std::vector<std::string> backed_up;
    std::vector<std::string> placed_new;
    bool replace_failed = false;
    std::wstring replace_reason;

    for (const std::string &rel_utf8 : new_rel_files) {
        const fs::path rel_p(utf8_to_wide(rel_utf8));
        const fs::path src_p = source_dir / rel_p;
        const fs::path dst_p = target_dir / rel_p;
        const fs::path bak_p = backup_dir / rel_p;

        SetLastError(ERROR_SUCCESS);
        const DWORD dst_attrs = GetFileAttributesW(dst_p.c_str());
        bool dst_exists = false;
        if (dst_attrs != INVALID_FILE_ATTRIBUTES) {
            dst_exists = true;
        } else {
            const DWORD attr_err = GetLastError();
            if (attr_err != ERROR_FILE_NOT_FOUND && attr_err != ERROR_PATH_NOT_FOUND) {
                replace_failed = true;
                replace_reason = L"无法检查旧文件 " + rel_p.wstring() + L"（" + utf8_to_wide(format_win32_error(attr_err))
                    + L"）";
                break;
            }
        }
        if (dst_exists) {
            DWORD move_err = ERROR_SUCCESS;
            if (!move_file_with_retry(dst_p, bak_p, &move_err)) {
                replace_failed = true;
                replace_reason = L"无法备份旧文件 " + rel_p.wstring() + L"（" + utf8_to_wide(format_win32_error(move_err))
                    + L"）";
                break;
            }
            backed_up.push_back(rel_utf8);
        }
        DWORD place_err = ERROR_SUCCESS;
        if (!move_file_with_retry(src_p, dst_p, &place_err)) {
            replace_failed = true;
            replace_reason = L"无法替换文件 " + rel_p.wstring() + L"（" + utf8_to_wide(format_win32_error(place_err))
                + L"）";
            break;
        }
        placed_new.push_back(rel_utf8);
    }

    if (replace_failed) {
        for (const std::string &rel_utf8 : placed_new) {
            const fs::path dst_p = target_dir / fs::path(utf8_to_wide(rel_utf8));
            clear_readonly_recursive(dst_p);
            DeleteFileW(dst_p.c_str());
        }
        bool rollback_all_ok = true;
        for (auto it = backed_up.rbegin(); it != backed_up.rend(); ++it) {
            const fs::path rel_p(utf8_to_wide(*it));
            const fs::path bak_p = backup_dir / rel_p;
            const fs::path dst_p = target_dir / rel_p;
            if (!move_file_with_retry(bak_p, dst_p)) {
                if (dst_p.has_parent_path()) {
                    fs::create_directories(dst_p.parent_path(), ec);
                }
                const DWORD attrs = GetFileAttributesW(dst_p.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                    SetFileAttributesW(dst_p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                }
                if (!CopyFileW(bak_p.c_str(), dst_p.c_str(), FALSE)) {
                    rollback_all_ok = false;
                }
            }
        }
        if (rollback_all_ok) {
            fs::remove_all(backup_dir, ec);
            finish_failed_update(replace_reason.empty() ? L"替换程序文件失败。" : replace_reason, true, false);
        } else {
            const std::wstring msg = (replace_reason.empty() ? L"替换程序文件失败。" : replace_reason)
                + L"（备份保留在 " + backup_dir.wstring() + L"）";
            finish_failed_update(msg, false, true);
        }
        return 3;
    }

    std::set<std::wstring> new_keys;
    for (const std::string &rel_utf8 : new_rel_files) {
        new_keys.insert(normalize_rel_key(rel_utf8));
    }

    std::set<std::wstring> candidate_dirs;
    for (const std::string &old_rel : old_entries) {
        const std::wstring key = normalize_rel_key(old_rel);
        if (key.empty() || new_keys.count(key) != 0) {
            continue;
        }
        const fs::path rel_p(utf8_to_wide(old_rel));
        const fs::path full_p = target_dir / rel_p;
        const DWORD attrs = GetFileAttributesW(full_p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                SetFileAttributesW(full_p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
            DeleteFileW(full_p.c_str());
        }
        fs::path parent = rel_p.parent_path();
        while (!parent.empty() && parent != parent.root_path()) {
            candidate_dirs.insert((target_dir / parent).lexically_normal().wstring());
            parent = parent.parent_path();
        }
    }

    std::vector<std::wstring> sorted_dirs(candidate_dirs.begin(), candidate_dirs.end());
    std::sort(sorted_dirs.begin(), sorted_dirs.end(), [](const std::wstring &a, const std::wstring &b) {
        return a.size() != b.size() ? a.size() > b.size() : a > b;
    });
    for (const std::wstring &dir_w : sorted_dirs) {
        RemoveDirectoryW(dir_w.c_str());
    }

    {
        std::ofstream out(inv_path, std::ios::binary | std::ios::trunc);
        if (out) {
            for (const std::string &rel_utf8 : new_rel_files) {
                out.write(rel_utf8.data(), static_cast<std::streamsize>(rel_utf8.size()));
                out.put('\n');
            }
        }
    }

    clear_readonly_recursive(backup_dir);
    fs::remove_all(backup_dir, ec);
    clear_readonly_recursive(source_dir);
    fs::remove_all(source_dir, ec);

    if (service_was_running) {
        start_playfast_service_best_effort();
    }

    if (relaunch) {
        std::wstring relaunch_args;
        if (!staging_dir.empty()) {
            relaunch_args = L"--cleanup-update-dir " + quote_win_arg(staging_dir.wstring())
                + L" --cleanup-wait-pid " + std::to_wstring(GetCurrentProcessId());
        }
        launch_app_de_elevated(target_dir / L"playfast.exe", relaunch_args, target_dir);
    }

    schedule_staging_self_delete(staging_dir, target_dir);
    return 0;
}

#else

std::filesystem::path executable_dir()
{
#  if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) {
        return {};
    }
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        return {};
    }
    std::error_code ec;
    const auto canonical = std::filesystem::canonical(buf.c_str(), ec);
    return (ec ? std::filesystem::path(buf.c_str()) : canonical).parent_path();
#  else
    std::vector<char> buf(4096, '\0');
    const ssize_t len = readlink("/proc/self/exe", buf.data(), buf.size() - 1);
    if (len <= 0) {
        return {};
    }
    buf[static_cast<size_t>(len)] = '\0';
    return std::filesystem::path(buf.data()).parent_path();
#  endif
}

RoleEntryFn load_role_entry(const char *module_base, const char *symbol_name, std::string &error)
{
    const std::filesystem::path dir = executable_dir();
#  if defined(__APPLE__)
    const std::string lib_name = std::string("lib") + module_base + ".dylib";
    const std::vector<std::filesystem::path> candidates = {
        dir / ".." / "Frameworks" / lib_name,
        dir / lib_name,
    };
#  else
    const std::string lib_name = std::string("lib") + module_base + ".so";
    const std::vector<std::filesystem::path> candidates = {
        dir / lib_name,
        dir / ".." / "lib" / "playfast" / lib_name,
    };
#  endif

    void *handle = nullptr;
    std::string last_err;
    for (const auto &candidate : candidates) {
        handle = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            break;
        }
        const char *e = dlerror();
        last_err = (e != nullptr) ? e : "unknown dlopen error";
    }
    if (handle == nullptr) {
        error = "failed to load " + lib_name + ": " + last_err;
        return nullptr;
    }

    dlerror();
    void *sym = dlsym(handle, symbol_name);
    const char *e = dlerror();
    if (sym == nullptr || e != nullptr) {
        error = "missing entry " + std::string(symbol_name) + " in " + lib_name + ": "
            + (e != nullptr ? e : "not found");
        return nullptr;
    }
    return reinterpret_cast<RoleEntryFn>(sym);
}

void report_launch_failure(Role, const std::string &message)
{
    std::fprintf(stderr, "playfast: %s\n", message.c_str());
    std::fflush(stderr);
}

#endif

Role detect_role(int argc, char *argv[])
{
    if (argc < 2 || argv[1] == nullptr) {
        return Role::Ui;
    }
    const std::string_view cmd = argv[1];
    if (cmd == "host") {
        return Role::Host;
    }
    if (cmd == "session") {
        return Role::Session;
    }
    if (cmd == "service") {
        return Role::Service;
    }
    if (cmd == "server") {
        return Role::Server;
    }
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        return Role::Help;
    }
    if (cmd == "--version" || cmd == "-v") {
        return Role::Version;
    }
    // Leave single-dash Qt options such as -platform and -style to QGuiApplication.
    return cmd.starts_with('-') && !cmd.starts_with("--") ? Role::Ui : Role::Unknown;
}

int dispatch(int argc, char *argv[])
{
#if defined(_WIN32)
    if (argc >= 2 && argv[1] != nullptr && std::string_view(argv[1]) == "--apply-portable-update") {
        return run_portable_update(argc, argv);
    }

    fs::path cleanup_dir;
    DWORD cleanup_wait_pid = 0;
    std::vector<char *> filtered_argv;
    filtered_argv.reserve(static_cast<size_t>(argc) + 1);
    if (argc > 0) {
        filtered_argv.push_back(argv[0]);
    }
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i] != nullptr ? argv[i] : "";
        if (arg == "--cleanup-update-dir" && i + 1 < argc) {
            cleanup_dir = fs::path(utf8_to_wide(argv[++i]));
            continue;
        }
        if (arg == "--cleanup-wait-pid" && i + 1 < argc) {
            cleanup_wait_pid = static_cast<DWORD>(std::strtoul(argv[++i], nullptr, 10));
            continue;
        }
        filtered_argv.push_back(argv[i]);
    }
    filtered_argv.push_back(nullptr);
    argc = static_cast<int>(filtered_argv.size() - 1);
    argv = filtered_argv.data();
#endif

    const Role role = detect_role(argc, argv);

#if defined(_WIN32)
    if (!cleanup_dir.empty()) {
        std::thread cleanup_worker(perform_post_update_cleanup, std::move(cleanup_dir), cleanup_wait_pid);
        if (role == Role::Ui) {
            cleanup_worker.detach();
        } else {
            cleanup_worker.join();
        }
    }
    if (role != Role::Ui) {
        attach_parent_console_if_needed(role == Role::Server);
    }
#endif

    if (role == Role::Unknown) {
        std::fprintf(stderr, "playfast: unknown subcommand: %s\n", argv[1]);
        print_help();
        return 2;
    }
    if (role == Role::Help) {
        print_help();
        return 0;
    }
    if (role == Role::Version) {
        std::fprintf(stdout, "playfast %s\n", PF_VERSION_STRING);
        std::fflush(stdout);
        return 0;
    }
    if (role == Role::Server) {
#if defined(_WIN32)
        return launch_server(argc, argv);
#else
        const std::filesystem::path exe_path = executable_dir() / "playfast-server";
        std::vector<char *> exec_argv;
        std::string prog = exe_path.string();
        exec_argv.push_back(prog.data());
        for (int i = 2; i < argc; ++i) {
            exec_argv.push_back(argv[i]);
        }
        exec_argv.push_back(nullptr);
        execv(prog.c_str(), exec_argv.data());
        report_launch_failure(role, "failed to exec " + prog);
        return 1;
#endif
    }
    const char *module_base = nullptr;
    const char *symbol_name = nullptr;
    bool strip_subcommand = false;

    switch (role) {
    case Role::Ui:
        module_base = "playfast_ui";
        symbol_name = "pf_run_ui";
        strip_subcommand = false;
        break;
    case Role::Host:
        module_base = "playfast_host";
        symbol_name = "pf_run_host";
        strip_subcommand = true;
        break;
    case Role::Session:
        module_base = "playfast_session";
        symbol_name = "pf_run_session";
        strip_subcommand = true;
        break;
    case Role::Service:
#if defined(_WIN32)
        if (argc >= 3 && argv[2] != nullptr && std::string_view(argv[2]) == "--worker") {
            module_base = "playfast_service_worker";
            symbol_name = "pf_run_service_worker";
        } else {
            module_base = "playfast_service";
            symbol_name = "pf_run_service";
        }
        strip_subcommand = true;
        break;
#else
        std::fprintf(stderr, "playfast service: system daemon mode on this platform is not implemented yet.\n");
        std::fflush(stderr);
        return 2;
#endif
    default:
        return 2;
    }

    std::string error;
    const RoleEntryFn entry = load_role_entry(module_base, symbol_name, error);
    if (entry == nullptr) {
        report_launch_failure(role, error);
        return 1;
    }

    if (!strip_subcommand) {
        return entry(argc, argv);
    }

    std::vector<char *> sub_argv;
    sub_argv.reserve(static_cast<size_t>(argc));
    sub_argv.push_back(argv[0]);
    for (int i = 2; i < argc; ++i) {
        sub_argv.push_back(argv[i]);
    }
    sub_argv.push_back(nullptr);
    return entry(static_cast<int>(sub_argv.size() - 1), sub_argv.data());
}

} // namespace

#if defined(_WIN32)

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    enable_per_monitor_dpi_awareness();

    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr || wargc <= 0) {
        return 1;
    }

    std::vector<std::string> storage;
    storage.reserve(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        storage.push_back(wide_to_utf8(wargv[i]));
    }
    LocalFree(wargv);

    std::vector<char *> argv;
    argv.reserve(storage.size() + 1);
    for (std::string &arg : storage) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    return dispatch(static_cast<int>(storage.size()), argv.data());
}

#else

int main(int argc, char *argv[])
{
    return dispatch(argc, argv);
}

#endif
