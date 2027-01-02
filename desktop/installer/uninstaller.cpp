// playfast 纯原生 Win32 + Direct2D 卸载程序（uninstall.exe，与安装器同款无边框界面，零外部依赖）。
//
// 核心机制：
//   - 双击或从“控制面板\程序\程序和功能”启动时，自动克隆自身到 %TEMP% 临时目录运行，彻底释放对安装目录与
//     uninstall.exe 自身的文件句柄占用，从而可完整删除整个安装目录。
//   - 严格依据安装时生成的 .playfast_manifest 文件清单定点清理并自底向上移除空目录，默认保留用户配置与私放文件；
//     提供“删除用户文件”勾选框（及 --delete-user-files 参数），勾选后一并清理用户身份证书、历史记录、服务配置与缓存。
//   - 自动检测并按需提权停止/卸载该目录下的 PlayfastService 系统服务，清理桌面/开始菜单快捷方式与控制面板注册表项。

#include "archive_format.h"
#include "ui_common.h"
#include "../../core/src/win/firewall_util.h"

#include <sddl.h>
#include <shobjidl.h>
#include <winsvc.h>

#include <cstdio>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace pf::ui;

constexpr UINT WM_APP_UNINST_PROGRESS = WM_APP + 20; // wParam = 0..100
constexpr UINT WM_APP_UNINST_DONE = WM_APP + 21;     // wParam = 1(ok) / 0(fail)
constexpr UINT_PTR kAnimTimerId = 1;

constexpr const wchar_t *kWindowsServiceName = L"PlayfastService";

std::wstring query_reg_sz(HKEY root, const wchar_t *subkey, const wchar_t *value_name)
{
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(
            root, subkey, value_name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buf, &bytes) == ERROR_SUCCESS
        && buf[0] != L'\0') {
        return buf;
    }
    return {};
}

std::wstring resolve_uninstall_target_dir(const std::wstring &cli_dir)
{
    if (!cli_dir.empty()) {
        return fs::path(cli_dir).lexically_normal().wstring();
    }

    // 优先检查当前 uninstall.exe 所在目录是否是安装目录
    const fs::path self_dir = fs::path(current_executable_path()).parent_path();
    std::error_code ec;
    if (!self_dir.empty()
        && (fs::is_regular_file(self_dir / kManifestFileName, ec)
            || fs::is_regular_file(self_dir / L"playfast.exe", ec))) {
        return self_dir.lexically_normal().wstring();
    }

    std::wstring reg_dir = query_reg_sz(HKEY_CURRENT_USER, kUninstallRegSubkey, L"InstallLocation");
    if (!reg_dir.empty()) {
        return fs::path(reg_dir).lexically_normal().wstring();
    }
    reg_dir = query_reg_sz(HKEY_LOCAL_MACHINE, kUninstallRegSubkey, L"InstallLocation");
    if (!reg_dir.empty()) {
        return fs::path(reg_dir).lexically_normal().wstring();
    }
    reg_dir = query_reg_sz(HKEY_CURRENT_USER, kAppRegSubkey, L"InstallDir");
    if (!reg_dir.empty()) {
        return fs::path(reg_dir).lexically_normal().wstring();
    }
    return {};
}

bool is_exe_inside_dir(const fs::path &exe_path, const fs::path &dir_path)
{
    if (exe_path.empty() || dir_path.empty()) {
        return false;
    }
    const std::wstring prefix = normalize_lower_dir_prefix(dir_path);
    std::error_code ec;
    fs::path norm_exe = fs::weakly_canonical(exe_path, ec);
    if (ec || norm_exe.empty()) {
        norm_exe = exe_path.lexically_normal();
    }
    std::wstring exe_str = norm_exe.wstring();
    for (wchar_t &c : exe_str) {
        if (c == L'/') {
            c = L'\\';
        }
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return !prefix.empty() && exe_str.size() > prefix.size() && exe_str.compare(0, prefix.size(), prefix) == 0;
}

std::wstring quote_arg(const std::wstring &arg)
{
    std::wstring out = L"\"";
    out += arg;
    if (!out.empty() && out.back() == L'\\') {
        out.push_back(L'\\');
    }
    out.push_back(L'"');
    return out;
}

bool ends_with_playfast_segment(const fs::path &p)
{
    std::wstring leaf = p.filename().wstring();
    if (leaf.empty()) {
        leaf = p.parent_path().filename().wstring();
    }
    for (wchar_t &c : leaf) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return leaf == L"playfast";
}

// 校验待递归清理的数据目录必须为绝对路径、非磁盘根目录/一级系统目录，且末级目录名严格为 playfast
bool is_safe_playfast_data_dir(const fs::path &dir)
{
    if (dir.empty() || !dir.is_absolute() || !dir.has_root_name()) {
        return false;
    }
    const fs::path norm = dir.lexically_normal();
    if (norm == norm.root_path()) {
        return false;
    }
    const fs::path parent = norm.has_filename() ? norm.parent_path() : norm.parent_path().parent_path();
    if (parent.empty() || parent == norm.root_path()) {
        return false;
    }
    return ends_with_playfast_segment(norm);
}

bool is_valid_sid_string(const std::wstring &sid)
{
    if (sid.size() < 6 || sid.compare(0, 4, L"S-1-") != 0) {
        return false;
    }
    for (size_t i = 4; i < sid.size(); ++i) {
        const wchar_t c = sid[i];
        if ((c < L'0' || c > L'9') && c != L'-') {
            return false;
        }
    }
    return true;
}

std::wstring current_process_user_sid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) {
        CloseHandle(token);
        return {};
    }
    std::vector<uint8_t> buf(size);
    std::wstring out;
    if (GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
        const auto *tu = reinterpret_cast<const TOKEN_USER *>(buf.data());
        LPWSTR sid_str = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &sid_str) && sid_str != nullptr) {
            out = sid_str;
            LocalFree(sid_str);
        }
    }
    CloseHandle(token);
    return out;
}

void append_unique_playfast_dir(std::vector<fs::path> &out, std::set<std::wstring> &seen, const fs::path &candidate)
{
    if (!is_safe_playfast_data_dir(candidate)) {
        return;
    }
    const fs::path norm = candidate.lexically_normal();
    const std::wstring key = normalize_lower_dir_prefix(norm);
    if (!key.empty() && seen.insert(key).second) {
        out.push_back(norm);
    }
}

void collect_current_user_playfast_dirs(std::vector<fs::path> &out, std::set<std::wstring> &seen)
{
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known != nullptr) {
        const fs::path p = fs::path(known) / L"playfast";
        CoTaskMemFree(known);
        append_unique_playfast_dir(out, seen, p);
    }

    wchar_t env_buf[MAX_PATH * 2]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        append_unique_playfast_dir(out, seen, fs::path(env_buf) / L"playfast");
    }

    len = GetEnvironmentVariableW(L"USERPROFILE", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        append_unique_playfast_dir(out, seen, fs::path(env_buf) / L"AppData" / L"Local" / L"playfast");
    }

    known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known)) && known != nullptr) {
        const fs::path p = fs::path(known) / L"playfast";
        CoTaskMemFree(known);
        append_unique_playfast_dir(out, seen, p);
    }

    len = GetEnvironmentVariableW(L"APPDATA", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        append_unique_playfast_dir(out, seen, fs::path(env_buf) / L"playfast");
    }
}

void collect_service_playfast_dirs(std::vector<fs::path> &out, std::set<std::wstring> &seen)
{
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &known)) && known != nullptr) {
        const fs::path p = fs::path(known) / L"playfast";
        CoTaskMemFree(known);
        append_unique_playfast_dir(out, seen, p);
    }

    wchar_t env_buf[MAX_PATH * 2]{};
    const DWORD len = GetEnvironmentVariableW(L"ProgramData", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        append_unique_playfast_dir(out, seen, fs::path(env_buf) / L"playfast");
    } else {
        append_unique_playfast_dir(out, seen, fs::path(L"C:\\ProgramData\\playfast"));
    }
}

std::vector<fs::path> resolve_user_data_directories(const std::vector<fs::path> &override_dirs,
                                                    const std::vector<fs::path> &extra_dirs)
{
    std::vector<fs::path> out;
    std::set<std::wstring> seen;
    if (!override_dirs.empty()) {
        for (const fs::path &d : override_dirs) {
            append_unique_playfast_dir(out, seen, d);
        }
        return out;
    }

    collect_current_user_playfast_dirs(out, seen);
    for (const fs::path &d : extra_dirs) {
        append_unique_playfast_dir(out, seen, d);
    }
    collect_service_playfast_dirs(out, seen);
    return out;
}

struct UninstallCliOptions {
    std::wstring target_dir;
    bool silent = false;
    bool no_registry = false;
    bool from_temp = false;
    bool auto_start = false;
    bool verify_window = false;
    bool delete_user_files = false;
    DWORD waiter_pid = 0;
    std::wstring invoker_user_sid;
    std::vector<fs::path> override_user_data_dirs;
    std::vector<fs::path> extra_user_data_dirs;
    std::vector<fs::path> override_shortcut_dirs;
    std::vector<fs::path> extra_shortcut_dirs;
};

// 退出前后台延迟清理临时卸载程序副本（以及可选的空安装目录）
void schedule_self_temp_cleanup(const std::wstring &exe_path, const std::wstring &optional_empty_dir = {})
{
    if (exe_path.empty()) {
        return;
    }
    wchar_t comspec[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH) == 0) {
        wcscpy_s(comspec, L"C:\\Windows\\System32\\cmd.exe");
    }
    std::wstring cmd = L"\"";
    cmd += comspec;
    cmd += L"\" /d /c \"ping -n 2 127.0.0.1 >nul & del /f /q ";
    cmd += quote_arg(exe_path);
    if (!optional_empty_dir.empty()) {
        cmd += L" & rmdir /q ";
        cmd += quote_arg(optional_empty_dir);
    }
    cmd += L"\"";

    wchar_t temp_dir[MAX_PATH + 1]{};
    GetTempPathW(MAX_PATH, temp_dir);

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

// 将自身复制到 %TEMP% 再运行，确保原安装目录及其中的 uninstall.exe 不被自身进程锁定
bool relaunch_from_temp_clone(const std::wstring &target_dir, const UninstallCliOptions &opts, int &out_exit_code)
{
    wchar_t temp_dir_buf[MAX_PATH + 1]{};
    const DWORD temp_len = GetTempPathW(MAX_PATH, temp_dir_buf);
    if (temp_len == 0 || temp_len > MAX_PATH) {
        return false;
    }

    // 切走当前进程工作目录，释放对原安装目录的句柄占用
    SetCurrentDirectoryW(temp_dir_buf);

    const fs::path temp_dir(temp_dir_buf);
    const std::wstring stamp = std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    const fs::path temp_exe = temp_dir / (L"playfast_uninst_" + stamp + L".exe");

    const std::wstring self_exe = current_executable_path();
    if (!CopyFileW(self_exe.c_str(), temp_exe.c_str(), FALSE)) {
        return false;
    }

    // 静默模式下父进程需要同步等待子进程返回退出码；若同盘可将运行中的 uninstall.exe 先移入 %TEMP%，
    // 使子进程能够同步删净原安装目录。
    fs::path moved_self_path;
    bool self_moved_to_temp = false;
    if (opts.silent) {
        moved_self_path = temp_dir / (L"playfast_uninst_src_" + stamp + L".exe");
        if (MoveFileExW(self_exe.c_str(), moved_self_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            self_moved_to_temp = true;
        }
    }

    std::wstring cmd = quote_arg(temp_exe.wstring()) + L" --from-temp --uninstall-target " + quote_arg(target_dir);
    if (opts.silent) {
        cmd += L" --silent";
        if (!self_moved_to_temp) {
            cmd += L" --waiter-pid " + std::to_wstring(GetCurrentProcessId());
        }
    }
    if (opts.no_registry) {
        cmd += L" --no-registry";
    }
    if (opts.auto_start) {
        cmd += L" --autostart";
    }
    if (opts.delete_user_files) {
        cmd += L" --delete-user-files";
    }
    if (!opts.invoker_user_sid.empty()) {
        cmd += L" --user-sid " + quote_arg(opts.invoker_user_sid);
    }
    for (const fs::path &d : opts.override_user_data_dirs) {
        cmd += L" --user-data-dir " + quote_arg(d.wstring());
    }
    for (const fs::path &d : opts.extra_user_data_dirs) {
        cmd += L" --extra-user-dir " + quote_arg(d.wstring());
    }
    for (const fs::path &d : opts.override_shortcut_dirs) {
        cmd += L" --shortcut-dir " + quote_arg(d.wstring());
    }
    for (const fs::path &d : opts.extra_shortcut_dirs) {
        cmd += L" --extra-shortcut-dir " + quote_arg(d.wstring());
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const std::wstring work_dir = temp_dir.wstring();
    if (!CreateProcessW(temp_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, work_dir.c_str(), &si, &pi)) {
        DeleteFileW(temp_exe.c_str());
        if (self_moved_to_temp) {
            MoveFileExW(moved_self_path.c_str(), self_exe.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        return false;
    }

    CloseHandle(pi.hThread);
    if (opts.silent) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        DeleteFileW(temp_exe.c_str());
        if (self_moved_to_temp) {
            schedule_self_temp_cleanup(moved_self_path.wstring());
        } else if (code == 0) {
            schedule_self_temp_cleanup(self_exe, target_dir);
        }
        out_exit_code = static_cast<int>(code);
    } else {
        CloseHandle(pi.hProcess);
        out_exit_code = 0;
    }
    return true;
}

bool is_service_registered_in_dir(const fs::path &target_dir)
{
    const std::wstring prefix = normalize_lower_dir_prefix(target_dir);
    if (prefix.empty()) {
        return false;
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return false;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_QUERY_CONFIG);
    if (svc == nullptr) {
        CloseServiceHandle(scm);
        return false;
    }

    DWORD needed = 0;
    QueryServiceConfigW(svc, nullptr, 0, &needed);
    bool match = false;
    if (needed > 0 && needed < 65536) {
        std::vector<uint8_t> buf(needed);
        auto *cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW *>(buf.data());
        if (QueryServiceConfigW(svc, cfg, needed, &needed) && cfg->lpBinaryPathName != nullptr) {
            std::wstring bin_cmd(cfg->lpBinaryPathName);
            for (wchar_t &c : bin_cmd) {
                if (c == L'/') {
                    c = L'\\';
                }
                c = static_cast<wchar_t>(std::towlower(c));
            }
            match = (bin_cmd.find(prefix) != std::wstring::npos);
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return match;
}

void stop_and_delete_service_if_in_dir(const fs::path &target_dir)
{
    if (!is_service_registered_in_dir(target_dir)) {
        return;
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (svc != nullptr) {
        SERVICE_STATUS status{};
        ControlService(svc, SERVICE_CONTROL_STOP, &status);
        for (int i = 0; i < 20; ++i) {
            if (!QueryServiceStatus(svc, &status) || status.dwCurrentState == SERVICE_STOPPED) {
                break;
            }
            Sleep(150);
        }
        DeleteService(svc);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

bool does_hklm_uninstall_point_to_dir(const fs::path &target_dir)
{
    const std::wstring hklm_loc = query_reg_sz(HKEY_LOCAL_MACHINE, kUninstallRegSubkey, L"InstallLocation");
    if (hklm_loc.empty()) {
        return false;
    }
    return normalize_lower_dir_prefix(fs::path(hklm_loc)) == normalize_lower_dir_prefix(target_dir);
}

bool directory_tree_needs_elevation_to_delete(const fs::path &root_dir)
{
    const DWORD root_attrs = GetFileAttributesW(root_dir.c_str());
    if (root_attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    if ((root_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 || (root_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }

    const fs::path probe = root_dir / (L".pf_uninst_probe_" + std::to_wstring(GetCurrentProcessId()));
    HANDLE h = CreateFileW(probe.c_str(),
                           GENERIC_WRITE,
                           0,
                           nullptr,
                           CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_ACCESS_DENIED) {
            return true;
        }
    } else {
        CloseHandle(h);
    }

    std::vector<fs::path> stack{root_dir};
    while (!stack.empty()) {
        const fs::path cur = std::move(stack.back());
        stack.pop_back();

        std::wstring pattern = cur.wstring();
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
            pattern.push_back(L'\\');
        }
        pattern += L"*";

        WIN32_FIND_DATAW fd{};
        HANDLE hfind = FindFirstFileExW(
            pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (hfind == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED) {
                return true;
            }
            continue;
        }
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            const fs::path child = cur / fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                    stack.push_back(child);
                }
            } else {
                HANDLE fh = CreateFileW(child.c_str(),
                                        DELETE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr,
                                        OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL,
                                        nullptr);
                if (fh == INVALID_HANDLE_VALUE) {
                    if (GetLastError() == ERROR_ACCESS_DENIED
                        && (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) == 0) {
                        FindClose(hfind);
                        return true;
                    }
                } else {
                    CloseHandle(fh);
                }
            }
        } while (FindNextFileW(hfind, &fd));
        FindClose(hfind);
    }
    return false;
}

bool needs_elevation_for_uninstall(const fs::path &target_dir,
                                   bool delete_user_files,
                                   const std::vector<fs::path> &override_user_dirs,
                                   const std::vector<fs::path> &extra_user_dirs)
{
    if (is_process_elevated()) {
        return false;
    }
    if (is_service_registered_in_dir(target_dir) || does_hklm_uninstall_point_to_dir(target_dir)) {
        return true;
    }
    std::error_code ec;
    if (fs::is_directory(target_dir, ec)) {
        const fs::path probe = target_dir / (L".pf_uninst_probe_" + std::to_wstring(GetCurrentProcessId()));
        HANDLE h = CreateFileW(probe.c_str(),
                               GENERIC_WRITE,
                               0,
                               nullptr,
                               CREATE_ALWAYS,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED) {
                return true;
            }
        } else {
            CloseHandle(h);
        }
        if (delete_user_files && ends_with_playfast_segment(target_dir)
            && directory_tree_needs_elevation_to_delete(target_dir)) {
            return true;
        }
    }
    if (delete_user_files) {
        for (const fs::path &d : resolve_user_data_directories(override_user_dirs, extra_user_dirs)) {
            if (directory_tree_needs_elevation_to_delete(d)) {
                return true;
            }
        }
    }
    return false;
}

void delete_file_with_retry(const fs::path &p)
{
    for (int attempt = 0; attempt < 6; ++attempt) {
        const DWORD attrs = GetFileAttributesW(p.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            return;
        }
        if (attrs & FILE_ATTRIBUTE_READONLY) {
            SetFileAttributesW(p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (DeleteFileW(p.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) {
            return;
        }
        Sleep(120);
    }
}

void collect_current_user_shortcut_dirs(std::vector<fs::path> &out, std::set<std::wstring> &seen)
{
    const auto add_dir = [&](const fs::path &d) {
        if (d.empty() || !d.is_absolute()) {
            return;
        }
        const fs::path norm = d.lexically_normal();
        const std::wstring key = normalize_lower_dir_prefix(norm);
        if (!key.empty() && seen.insert(key).second) {
            out.push_back(norm);
        }
    };

    const KNOWNFOLDERID folder_ids[] = {
        FOLDERID_Desktop,
        FOLDERID_Programs,
        FOLDERID_PublicDesktop,
        FOLDERID_CommonPrograms,
    };
    for (const KNOWNFOLDERID &fid : folder_ids) {
        PWSTR dir_ptr = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(fid, 0, nullptr, &dir_ptr)) && dir_ptr != nullptr) {
            const fs::path p(dir_ptr);
            CoTaskMemFree(dir_ptr);
            add_dir(p);
        }
    }

    wchar_t env_buf[MAX_PATH * 2]{};
    DWORD len = GetEnvironmentVariableW(L"USERPROFILE", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        add_dir(fs::path(env_buf) / L"Desktop");
    }
    len = GetEnvironmentVariableW(L"APPDATA", env_buf, static_cast<DWORD>(std::size(env_buf)));
    if (len > 0 && len < std::size(env_buf)) {
        add_dir(fs::path(env_buf) / L"Microsoft" / L"Windows" / L"Start Menu" / L"Programs");
    }
}

std::vector<fs::path> resolve_shortcut_directories(const std::vector<fs::path> &override_dirs,
                                                   const std::vector<fs::path> &extra_dirs)
{
    std::vector<fs::path> out;
    std::set<std::wstring> seen;
    const auto add_dir = [&](const fs::path &d) {
        if (d.empty() || !d.is_absolute()) {
            return;
        }
        const fs::path norm = d.lexically_normal();
        const std::wstring key = normalize_lower_dir_prefix(norm);
        if (!key.empty() && seen.insert(key).second) {
            out.push_back(norm);
        }
    };

    if (!override_dirs.empty()) {
        for (const fs::path &d : override_dirs) {
            add_dir(d);
        }
        return out;
    }

    collect_current_user_shortcut_dirs(out, seen);
    for (const fs::path &d : extra_dirs) {
        add_dir(d);
    }
    return out;
}

void remove_shortcut_if_matching(const fs::path &lnk_path, const fs::path &target_dir)
{
    ScopedComInit com_guard;
    std::error_code ec;
    if (!fs::is_regular_file(lnk_path, ec)) {
        return;
    }

    const std::wstring target_prefix = normalize_lower_dir_prefix(target_dir);
    bool should_remove = false;

    ComPtr<IShellLinkW> link;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        ComPtr<IPersistFile> persist;
        if (SUCCEEDED(link.As(&persist)) && SUCCEEDED(persist->Load(lnk_path.c_str(), STGM_READ))) {
            // 1. 检查展开后的目标可执行文件路径（Windows 快捷方式常以 %USERPROFILE% / %LOCALAPPDATA% 保存 EXP_SZ_LINK）
            wchar_t target_buf[MAX_PATH * 4]{};
            if (SUCCEEDED(link->GetPath(target_buf, static_cast<int>(std::size(target_buf)), nullptr, 0))
                && target_buf[0] != L'\0') {
                const std::wstring expanded = expand_env_wstring(target_buf);
                if (is_exe_inside_dir(fs::path(expanded), target_dir)) {
                    should_remove = true;
                }
            }

            // 2. 检查原始路径展开环境变量后是否指向目标安装目录
            if (!should_remove) {
                wchar_t raw_buf[MAX_PATH * 4]{};
                if (SUCCEEDED(link->GetPath(raw_buf, static_cast<int>(std::size(raw_buf)), nullptr, SLGP_RAWPATH))
                    && raw_buf[0] != L'\0') {
                    const std::wstring expanded_raw = expand_env_wstring(raw_buf);
                    if (is_exe_inside_dir(fs::path(expanded_raw), target_dir)) {
                        should_remove = true;
                    }
                }
            }

            // 3. 检查快捷方式起始工作目录是否指向目标安装目录
            if (!should_remove && !target_prefix.empty()) {
                wchar_t wd_buf[MAX_PATH * 4]{};
                if (SUCCEEDED(link->GetWorkingDirectory(wd_buf, static_cast<int>(std::size(wd_buf))))
                    && wd_buf[0] != L'\0') {
                    const std::wstring expanded_wd = expand_env_wstring(wd_buf);
                    if (normalize_lower_dir_prefix(fs::path(expanded_wd)) == target_prefix) {
                        should_remove = true;
                    }
                }
            }

            // 4. 若是安装器创建的“playfast 远程桌面”专属快捷方式且目标文件已不存在，一并清理避免残留死链
            if (!should_remove) {
                wchar_t desc_buf[256]{};
                if (SUCCEEDED(link->GetDescription(desc_buf, static_cast<int>(std::size(desc_buf))))
                    && std::wcscmp(desc_buf, L"playfast 远程桌面") == 0) {
                    const std::wstring expanded = expand_env_wstring(target_buf);
                    if (expanded.empty() || !fs::exists(fs::path(expanded), ec)) {
                        should_remove = true;
                    }
                }
            }
        }
    }

    if (should_remove) {
        delete_file_with_retry(lnk_path);
        SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk_path.c_str(), nullptr);
        if (lnk_path.has_parent_path()) {
            const std::wstring parent_str = lnk_path.parent_path().wstring();
            SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, parent_str.c_str(), nullptr);
        }
    }
}

void cleanup_playfast_shortcuts(const fs::path &target_dir,
                                const std::vector<fs::path> &override_shortcut_dirs,
                                const std::vector<fs::path> &extra_shortcut_dirs)
{
    for (const fs::path &dir : resolve_shortcut_directories(override_shortcut_dirs, extra_shortcut_dirs)) {
        remove_shortcut_if_matching(dir / L"playfast.lnk", target_dir);
    }
}

void remove_empty_dir_with_retry(const fs::path &d)
{
    for (int attempt = 0; attempt < 6; ++attempt) {
        const DWORD attrs = GetFileAttributesW(d.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            return;
        }
        if (attrs & FILE_ATTRIBUTE_READONLY) {
            SetFileAttributesW(d.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (RemoveDirectoryW(d.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND
            || GetLastError() == ERROR_PATH_NOT_FOUND) {
            return;
        }
        Sleep(100);
    }
}

void delete_directory_tree_with_retry(const fs::path &root_dir)
{
    const DWORD root_attrs = GetFileAttributesW(root_dir.c_str());
    if (root_attrs == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (root_attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (root_attrs & FILE_ATTRIBUTE_DIRECTORY) {
            remove_empty_dir_with_retry(root_dir);
        } else {
            delete_file_with_retry(root_dir);
        }
        return;
    }
    if ((root_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return;
    }

    std::vector<fs::path> files;
    std::vector<fs::path> dirs;
    std::vector<fs::path> stack{root_dir};

    while (!stack.empty()) {
        const fs::path cur = std::move(stack.back());
        stack.pop_back();
        dirs.push_back(cur);

        std::wstring pattern = cur.wstring();
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
            pattern.push_back(L'\\');
        }
        pattern += L"*";

        WIN32_FIND_DATAW fd{};
        HANDLE hfind = FindFirstFileExW(
            pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (hfind == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            const fs::path child = cur / fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    dirs.push_back(child);
                } else {
                    stack.push_back(child);
                }
            } else {
                files.push_back(child);
            }
        } while (FindNextFileW(hfind, &fd));
        FindClose(hfind);
    }

    for (const fs::path &f : files) {
        delete_file_with_retry(f);
    }
    std::sort(dirs.begin(), dirs.end(), [](const fs::path &a, const fs::path &b) {
        return a.wstring().size() > b.wstring().size();
    });
    for (const fs::path &d : dirs) {
        remove_empty_dir_with_retry(d);
    }
}

void cleanup_user_data_directories(const std::vector<fs::path> &override_dirs, const std::vector<fs::path> &extra_dirs)
{
    for (const fs::path &dir : resolve_user_data_directories(override_dirs, extra_dirs)) {
        if (is_safe_playfast_data_dir(dir)) {
            delete_directory_tree_with_retry(dir);
        }
    }
}

void cleanup_registry_entries(const fs::path &target_dir, bool delete_user_files, const std::wstring &invoker_user_sid)
{
    const std::wstring target_prefix = normalize_lower_dir_prefix(target_dir);

    const std::wstring hkcu_uninst_loc = query_reg_sz(HKEY_CURRENT_USER, kUninstallRegSubkey, L"InstallLocation");
    if (hkcu_uninst_loc.empty() || normalize_lower_dir_prefix(fs::path(hkcu_uninst_loc)) == target_prefix) {
        RegDeleteKeyExW(HKEY_CURRENT_USER, kUninstallRegSubkey, KEY_WOW64_64KEY, 0);
    }

    if (delete_user_files) {
        // 完整清理 HKCU\Software\playfast 及其子项（包括 QSettings 持久化的设备历史、服务器配置与界面偏好）
        RegDeleteTreeW(HKEY_CURRENT_USER, kAppRegSubkey);
        RegDeleteKeyExW(HKEY_CURRENT_USER, kAppRegSubkey, KEY_WOW64_64KEY, 0);

        if (is_valid_sid_string(invoker_user_sid)) {
            const std::wstring hku_app_subkey = invoker_user_sid + L"\\" + kAppRegSubkey;
            RegDeleteTreeW(HKEY_USERS, hku_app_subkey.c_str());
            RegDeleteKeyExW(HKEY_USERS, hku_app_subkey.c_str(), KEY_WOW64_64KEY, 0);

            const std::wstring hku_uninst_subkey = invoker_user_sid + L"\\" + kUninstallRegSubkey;
            const std::wstring hku_uninst_loc = query_reg_sz(HKEY_USERS, hku_uninst_subkey.c_str(), L"InstallLocation");
            if (hku_uninst_loc.empty() || normalize_lower_dir_prefix(fs::path(hku_uninst_loc)) == target_prefix) {
                RegDeleteKeyExW(HKEY_USERS, hku_uninst_subkey.c_str(), KEY_WOW64_64KEY, 0);
            }
        }
    } else {
        const std::wstring hkcu_app_loc = query_reg_sz(HKEY_CURRENT_USER, kAppRegSubkey, L"InstallDir");
        if (hkcu_app_loc.empty() || normalize_lower_dir_prefix(fs::path(hkcu_app_loc)) == target_prefix) {
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kAppRegSubkey, L"InstallDir");
            RegDeleteKeyValueW(HKEY_CURRENT_USER, kAppRegSubkey, L"Version");
            // 仅当不存在 QSettings 用户配置子项时移除空的 Software\playfast 键，保留用户偏好与历史记录
            RegDeleteKeyExW(HKEY_CURRENT_USER, kAppRegSubkey, KEY_WOW64_64KEY, 0);
        }
    }

    if (is_process_elevated()) {
        const std::wstring hklm_loc = query_reg_sz(HKEY_LOCAL_MACHINE, kUninstallRegSubkey, L"InstallLocation");
        if (hklm_loc.empty() || normalize_lower_dir_prefix(fs::path(hklm_loc)) == target_prefix) {
            RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kUninstallRegSubkey, KEY_WOW64_64KEY, 0);
        }
    }
}

template <typename ProgressFn>
bool perform_uninstall(const fs::path &target_dir,
                       bool clean_registry_and_shortcuts,
                       bool delete_user_files,
                       DWORD waiter_pid,
                       const std::wstring &invoker_user_sid,
                       const std::vector<fs::path> &override_user_dirs,
                       const std::vector<fs::path> &extra_user_dirs,
                       const std::vector<fs::path> &override_shortcut_dirs,
                       const std::vector<fs::path> &extra_shortcut_dirs,
                       ProgressFn &&on_progress,
                       std::wstring &out_error)
{
    if (target_dir.empty() || !target_dir.is_absolute()) {
        out_error = L"未找到有效的安装目录。";
        return false;
    }

    ScopedComInit com_guard;

    on_progress(3);
    stop_and_delete_service_if_in_dir(target_dir);
    stop_running_processes_in_dir(target_dir, waiter_pid);
    on_progress(8);

    if (clean_registry_and_shortcuts || !override_shortcut_dirs.empty()) {
        cleanup_playfast_shortcuts(target_dir, override_shortcut_dirs, extra_shortcut_dirs);
    }
    if (clean_registry_and_shortcuts) {
        pf::win::remove_playfast_firewall_rules((target_dir / L"playfast.exe").wstring());
    }
    on_progress(12);

    std::error_code ec;
    if (fs::is_directory(target_dir, ec)) {
        std::vector<fs::path> files_to_delete;
        std::set<std::wstring> dirs_to_prune;
        bool verified_install_dir = false;

        const fs::path manifest_path = target_dir / kManifestFileName;
        if (fs::is_regular_file(manifest_path, ec)) {
            verified_install_dir = true;
            std::ifstream in(manifest_path, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                    line.pop_back();
                }
                if (!pf::inst::is_safe_relative_path(line)) {
                    continue;
                }
                const fs::path rel = fs::path(utf8_to_wide(line));
                const fs::path full = target_dir / rel;
                files_to_delete.push_back(full);

                fs::path parent = rel.parent_path();
                while (!parent.empty() && parent != parent.root_path()) {
                    dirs_to_prune.insert((target_dir / parent).lexically_normal().wstring());
                    parent = parent.parent_path();
                }
            }
            files_to_delete.push_back(manifest_path);
            files_to_delete.push_back(target_dir / L"uninstall.exe");
        } else if (fs::is_regular_file(target_dir / L"playfast.exe", ec)) {
            verified_install_dir = true;
            // 若清单文件被用户误删，仅在确认目录含 playfast.exe 时回退枚举清理已知结构
            for (const fs::directory_entry &de : fs::recursive_directory_iterator(target_dir, ec)) {
                if (de.is_regular_file(ec)) {
                    files_to_delete.push_back(de.path());
                } else if (de.is_directory(ec)) {
                    dirs_to_prune.insert(de.path().lexically_normal().wstring());
                }
            }
        }

        const size_t total_files = std::max<size_t>(1, files_to_delete.size());
        int last_pct = 12;
        for (size_t i = 0; i < files_to_delete.size(); ++i) {
            delete_file_with_retry(files_to_delete[i]);
            const int pct = 12 + static_cast<int>(((i + 1) * 76u) / total_files);
            if (pct > last_pct) {
                last_pct = pct;
                on_progress(std::min(88, pct));
            }
        }

        // 按路径长度从深到浅尝试删除空子目录（RemoveDirectoryW 仅会移除空目录，未勾选删除用户文件时不误删用户自建文件）
        std::vector<std::wstring> sorted_dirs(dirs_to_prune.begin(), dirs_to_prune.end());
        std::sort(sorted_dirs.begin(), sorted_dirs.end(), [](const std::wstring &a, const std::wstring &b) {
            return a.size() > b.size();
        });
        for (const std::wstring &d : sorted_dirs) {
            RemoveDirectoryW(d.c_str());
        }

        const fs::path norm_target = target_dir.lexically_normal();
        if (delete_user_files && verified_install_dir && norm_target != norm_target.root_path()
            && ends_with_playfast_segment(norm_target)) {
            delete_directory_tree_with_retry(norm_target);
        } else {
            if (delete_user_files && verified_install_dir) {
                const fs::path server_data_dir = norm_target / L"data";
                if (fs::is_regular_file(server_data_dir / L"server.key", ec)
                    || fs::is_regular_file(server_data_dir / L"devices.tab", ec)) {
                    delete_file_with_retry(server_data_dir / L"server.key");
                    delete_file_with_retry(server_data_dir / L"devices.tab");
                    RemoveDirectoryW(server_data_dir.c_str());
                }
            }
            RemoveDirectoryW(target_dir.c_str());
        }
    }

    on_progress(92);
    if (delete_user_files) {
        cleanup_user_data_directories(override_user_dirs, extra_user_dirs);
    }

    on_progress(96);
    if (clean_registry_and_shortcuts) {
        cleanup_registry_entries(target_dir, delete_user_files, invoker_user_sid);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    on_progress(100);
    return true;
}

enum class UiState {
    Confirm,
    Uninstalling,
    Finished,
};

enum class HitPart {
    None,
    MinButton,
    CloseButton,
    PrimaryButton,
    DeleteUserFilesCheckbox,
};

class UninstallerWindow {
public:
    UninstallerWindow(HINSTANCE hinst, std::wstring target_dir, const UninstallCliOptions &opts)
        : hinst_(hinst)
        , dark_mode_(query_system_dark_mode())
        , palette_(make_palette(dark_mode_))
        , target_dir_(std::move(target_dir))
        , auto_start_(opts.auto_start)
        , from_temp_(opts.from_temp)
        , no_registry_(opts.no_registry)
        , delete_user_files_(opts.delete_user_files)
        , invoker_user_sid_(opts.invoker_user_sid)
        , override_user_data_dirs_(opts.override_user_data_dirs)
        , extra_user_data_dirs_(opts.extra_user_data_dirs)
        , override_shortcut_dirs_(opts.override_shortcut_dirs)
        , extra_shortcut_dirs_(opts.extra_shortcut_dirs)
        , exe_path_(current_executable_path())
    {
    }

    ~UninstallerWindow()
    {
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    bool init_and_show(int nCmdShow)
    {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf()))) {
            return false;
        }
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(dwrite_.GetAddressOf())))) {
            return false;
        }
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));

        wordmark_geom_ = build_svg_path_geometry(d2d_factory_.Get(), kWordmarkSvgPath);
        d2d_factory_->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND,
                                        D2D1_CAP_STYLE_ROUND,
                                        D2D1_CAP_STYLE_ROUND,
                                        D2D1_LINE_JOIN_ROUND,
                                        2.0f),
            nullptr,
            0,
            &round_stroke_);
        create_text_formats();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc = &UninstallerWindow::wnd_proc_entry_thunk;
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hinst_, MAKEINTRESOURCEW(kResIdAppIcon));
        wc.hIconSm = static_cast<HICON>(
            LoadImageW(hinst_, MAKEINTRESOURCEW(kResIdAppIcon), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.lpszClassName = L"PlayfastNativeUninstallerWnd";
        RegisterClassExW(&wc);

        POINT cursor_pt{};
        GetCursorPos(&cursor_pt);
        HMONITOR mon = MonitorFromPoint(cursor_pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(mon, &mi);

        dpi_ = static_cast<float>(query_monitor_dpi(mon));

        int win_w = dip_to_px(kWindowWidthDip);
        int win_h = dip_to_px(kWindowHeightDip);
        const int mon_w = mi.rcWork.right - mi.rcWork.left;
        const int mon_h = mi.rcWork.bottom - mi.rcWork.top;
        int pos_x = mi.rcWork.left + (mon_w - win_w) / 2;
        int pos_y = mi.rcWork.top + (mon_h - win_h) / 2;

        hwnd_ = CreateWindowExW(
            WS_EX_APPWINDOW,
            wc.lpszClassName,
            L"playfast 卸载程序",
            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN,
            pos_x,
            pos_y,
            win_w,
            win_h,
            nullptr,
            nullptr,
            hinst_,
            this);
        if (hwnd_ == nullptr) {
            return false;
        }

        const UINT actual_dpi = GetDpiForWindow(hwnd_);
        if (actual_dpi > 0 && static_cast<float>(actual_dpi) != dpi_) {
            dpi_ = static_cast<float>(actual_dpi);
            win_w = dip_to_px(kWindowWidthDip);
            win_h = dip_to_px(kWindowHeightDip);
            pos_x = mi.rcWork.left + (mon_w - win_w) / 2;
            pos_y = mi.rcWork.top + (mon_h - win_h) / 2;
            SetWindowPos(hwnd_, nullptr, pos_x, pos_y, win_w, win_h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }

        apply_dwm_attributes();

        if (target_dir_.empty()) {
            error_msg_ = L"未检测到已安装的 playfast 目录。";
        }

        if (nCmdShow != SW_HIDE) {
            ShowWindow(hwnd_, nCmdShow);
            UpdateWindow(hwnd_);
        }

        if (auto_start_ && !target_dir_.empty()) {
            start_uninstall();
        }
        return true;
    }

    int verify_window_geometry() const
    {
        if (hwnd_ == nullptr) {
            return 1;
        }
        RECT win_rc{};
        RECT cli_rc{};
        GetWindowRect(hwnd_, &win_rc);
        GetClientRect(hwnd_, &cli_rc);
        const int win_w = win_rc.right - win_rc.left;
        const int win_h = win_rc.bottom - win_rc.top;
        const int cli_w = cli_rc.right - cli_rc.left;
        const int cli_h = cli_rc.bottom - cli_rc.top;
        const int expected_w = dip_to_px(kWindowWidthDip);
        const int expected_h = dip_to_px(kWindowHeightDip);
        const bool has_caption = (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
        const D2D1_RECT_F btn_rc = primary_button_rect();
        const D2D1_RECT_F chk_rc = delete_user_files_checkbox_rect();
        const D2D1_RECT_F path_rc = path_display_rect();
        const bool layout_invalid = (btn_rc.bottom >= chk_rc.top)
            || (chk_rc.bottom >= 250.0f)
            || (path_rc.bottom > kWindowHeightDip - 24.0f);
        DestroyWindow(hwnd_);
        if (has_caption || win_w != expected_w || win_h != expected_h || cli_w != expected_w || cli_h != expected_h) {
            return 2;
        }
        if (layout_invalid) {
            return 3;
        }
        return 0;
    }

private:
    static LRESULT CALLBACK wnd_proc_entry_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        UninstallerWindow *self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
            self = static_cast<UninstallerWindow *>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<UninstallerWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self != nullptr) {
            return self->handle_message(msg, wp, lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    int dip_to_px(float dip) const noexcept
    {
        return static_cast<int>(std::lround(dip * dpi_ / 96.0f));
    }

    D2D1_POINT_2F px_to_dip(int x, int y) const noexcept
    {
        const float scale = 96.0f / dpi_;
        return D2D1::Point2F(static_cast<float>(x) * scale, static_cast<float>(y) * scale);
    }

    static constexpr const wchar_t *kDeleteUserFilesLabel = L"删除用户文件";
    static constexpr float kCheckboxBoxSizeDip = 18.0f;
    static constexpr float kCheckboxGapDip = 8.0f;
    static constexpr float kCheckboxCenterYDip = 225.0f;

    static D2D1_RECT_F min_button_rect() noexcept { return D2D1::RectF(408.0f, 0.0f, 454.0f, 36.0f); }
    static D2D1_RECT_F close_button_rect() noexcept { return D2D1::RectF(454.0f, 0.0f, 500.0f, 36.0f); }
    D2D1_RECT_F primary_button_rect() const noexcept
    {
        return (state_ == UiState::Confirm) ? D2D1::RectF(150.0f, 154.0f, 350.0f, 202.0f)
                                            : D2D1::RectF(150.0f, 166.0f, 350.0f, 214.0f);
    }
    static D2D1_RECT_F path_display_rect() noexcept { return D2D1::RectF(36.0f, 274.0f, 464.0f, 312.0f); }
    static D2D1_RECT_F progress_bar_rect() noexcept { return D2D1::RectF(70.0f, 204.0f, 430.0f, 214.0f); }

    float measure_delete_checkbox_text_width() const noexcept
    {
        float text_w = 78.0f;
        if (dwrite_ && fmt_label_left_) {
            ComPtr<IDWriteTextLayout> layout;
            const UINT32 len = static_cast<UINT32>(std::wcslen(kDeleteUserFilesLabel));
            if (SUCCEEDED(dwrite_->CreateTextLayout(
                    kDeleteUserFilesLabel, len, fmt_label_left_.Get(), 260.0f, 24.0f, &layout))) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(layout->GetMetrics(&tm)) && tm.width > 0.0f) {
                    text_w = std::ceil(tm.width);
                }
            }
        }
        return text_w;
    }

    D2D1_RECT_F delete_user_files_checkbox_rect() const noexcept
    {
        const float total_w = kCheckboxBoxSizeDip + kCheckboxGapDip + measure_delete_checkbox_text_width();
        const float start_x = (kWindowWidthDip - total_w) * 0.5f;
        return D2D1::RectF(start_x - 6.0f,
                           kCheckboxCenterYDip - 14.0f,
                           start_x + total_w + 6.0f,
                           kCheckboxCenterYDip + 14.0f);
    }

    void apply_dwm_attributes()
    {
        const BOOL dark = dark_mode_ ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        const DWORD corner = DWMWCP_ROUND;
        DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    }

    void create_text_formats()
    {
        dwrite_->CreateTextFormat(L"Microsoft YaHei UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  16.0f,
                                  L"zh-CN",
                                  &fmt_primary_btn_);
        if (fmt_primary_btn_) {
            fmt_primary_btn_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_primary_btn_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        dwrite_->CreateTextFormat(L"Microsoft YaHei UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  12.5f,
                                  L"zh-CN",
                                  &fmt_small_);
        if (fmt_small_) {
            fmt_small_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_small_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        dwrite_->CreateTextFormat(L"Microsoft YaHei UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  13.0f,
                                  L"zh-CN",
                                  &fmt_label_left_);
        if (fmt_label_left_) {
            fmt_label_left_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            fmt_label_left_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        dwrite_->CreateTextFormat(L"Microsoft YaHei UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  13.0f,
                                  L"zh-CN",
                                  &fmt_path_left_);
        if (fmt_path_left_) {
            fmt_path_left_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            fmt_path_left_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            fmt_path_left_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(fmt_path_left_.Get(), &ellipsis))) {
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                fmt_path_left_->SetTrimming(&trim, ellipsis.Get());
            }
        }

        dwrite_->CreateTextFormat(L"Segoe UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  26.0f,
                                  L"zh-CN",
                                  &fmt_percent_);
        if (fmt_percent_) {
            fmt_percent_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_percent_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    void ensure_logo_bitmap()
    {
        const UINT target_px = static_cast<UINT>(std::max(16, dip_to_px(64.0f)));
        if (logo_bitmap_ && logo_bitmap_px_ == target_px) {
            return;
        }
        logo_bitmap_ = load_png_resource_bitmap(hinst_, kResIdLogoPng, wic_.Get(), rt_.Get(), target_px, dpi_);
        if (logo_bitmap_) {
            logo_bitmap_px_ = target_px;
        }
    }

    bool ensure_render_target()
    {
        if (!rt_) {
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            const D2D1_SIZE_U sz = D2D1::SizeU(
                static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)));
            D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties();
            rt_props.dpiX = dpi_;
            rt_props.dpiY = dpi_;
            if (FAILED(d2d_factory_->CreateHwndRenderTarget(
                    rt_props, D2D1::HwndRenderTargetProperties(hwnd_, sz), &rt_))) {
                return false;
            }
            rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_);
            logo_bitmap_.Reset();
        }
        ensure_logo_bitmap();
        return true;
    }

    void discard_render_target()
    {
        logo_bitmap_.Reset();
        brush_.Reset();
        rt_.Reset();
    }

    HitPart hit_test_dip(D2D1_POINT_2F pt) const noexcept
    {
        if (point_in_rect(pt, min_button_rect())) {
            return HitPart::MinButton;
        }
        if (state_ != UiState::Uninstalling && point_in_rect(pt, close_button_rect())) {
            return HitPart::CloseButton;
        }
        if (state_ == UiState::Confirm) {
            if (!target_dir_.empty()) {
                if (point_in_rect(pt, primary_button_rect())) {
                    return HitPart::PrimaryButton;
                }
                if (point_in_rect(pt, delete_user_files_checkbox_rect())) {
                    return HitPart::DeleteUserFilesCheckbox;
                }
            }
        } else if (state_ == UiState::Finished) {
            if (point_in_rect(pt, primary_button_rect())) {
                return HitPart::PrimaryButton;
            }
        }
        return HitPart::None;
    }

    bool relaunch_elevated_autouninstall()
    {
        std::wstring params;
        if (from_temp_) {
            params += L"--from-temp ";
        }
        if (no_registry_) {
            params += L"--no-registry ";
        }
        params += L"--autostart --uninstall-target " + quote_arg(target_dir_);
        if (delete_user_files_) {
            params += L" --delete-user-files";
            const std::wstring cur_sid = invoker_user_sid_.empty() ? current_process_user_sid() : invoker_user_sid_;
            if (!cur_sid.empty()) {
                params += L" --user-sid " + quote_arg(cur_sid);
            }
            if (!override_user_data_dirs_.empty()) {
                for (const fs::path &d : override_user_data_dirs_) {
                    params += L" --user-data-dir " + quote_arg(d.wstring());
                }
            } else {
                std::vector<fs::path> user_dirs;
                std::set<std::wstring> seen;
                collect_current_user_playfast_dirs(user_dirs, seen);
                for (const fs::path &d : extra_user_data_dirs_) {
                    append_unique_playfast_dir(user_dirs, seen, d);
                }
                for (const fs::path &d : user_dirs) {
                    params += L" --extra-user-dir " + quote_arg(d.wstring());
                }
            }
        }

        if (!override_shortcut_dirs_.empty()) {
            for (const fs::path &d : override_shortcut_dirs_) {
                params += L" --shortcut-dir " + quote_arg(d.wstring());
            }
        } else {
            std::vector<fs::path> sc_dirs;
            std::set<std::wstring> seen_sc;
            collect_current_user_shortcut_dirs(sc_dirs, seen_sc);
            for (const fs::path &d : extra_shortcut_dirs_) {
                const fs::path norm = d.lexically_normal();
                if (seen_sc.insert(normalize_lower_dir_prefix(norm)).second) {
                    sc_dirs.push_back(norm);
                }
            }
            for (const fs::path &d : sc_dirs) {
                params += L" --extra-shortcut-dir " + quote_arg(d.wstring());
            }
        }

        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.hwnd = hwnd_;
        sei.lpVerb = L"runas";
        sei.lpFile = exe_path_.c_str();
        sei.lpParameters = params.c_str();
        sei.nShow = SW_SHOWNORMAL;

        if (!ShellExecuteExW(&sei)) {
            return false;
        }
        if (sei.hProcess != nullptr) {
            CloseHandle(sei.hProcess);
        }
        // 已移交提权进程继续运行并由提权进程退出时清理临时 exe
        skip_self_cleanup_ = true;
        DestroyWindow(hwnd_);
        return true;
    }

    void start_uninstall()
    {
        if (state_ != UiState::Confirm || target_dir_.empty()) {
            return;
        }

        const fs::path target_path = fs::path(target_dir_).lexically_normal();
        if (needs_elevation_for_uninstall(
                target_path, delete_user_files_, override_user_data_dirs_, extra_user_data_dirs_)) {
            if (auto_start_) {
                auto_start_ = false;
                error_msg_ = L"未能获取管理员高完整性权限，请从资源管理器右键卸载程序选择“以管理员身份运行”。";
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            if (relaunch_elevated_autouninstall()) {
                return;
            }
            error_msg_ = L"卸载该目录或清理服务数据需要管理员权限，授权已取消。";
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        error_msg_.clear();
        state_ = UiState::Uninstalling;
        hover_part_ = HitPart::None;
        down_part_ = HitPart::None;
        displayed_progress_ = 0.0f;
        target_progress_ = 0;
        worker_finished_ = false;
        worker_succeeded_ = false;

        SetTimer(hwnd_, kAnimTimerId, 16, nullptr);
        InvalidateRect(hwnd_, nullptr, FALSE);

        if (worker_.joinable()) {
            worker_.join();
        }
        const HWND notify_hwnd = hwnd_;
        const bool clean_reg = !no_registry_;
        const bool del_user = delete_user_files_;
        const std::wstring invoker_sid = invoker_user_sid_;
        const std::vector<fs::path> override_dirs = override_user_data_dirs_;
        const std::vector<fs::path> extra_dirs = extra_user_data_dirs_;
        const std::vector<fs::path> override_sc_dirs = override_shortcut_dirs_;
        const std::vector<fs::path> extra_sc_dirs = extra_shortcut_dirs_;
        worker_ = std::thread([this,
                               notify_hwnd,
                               target_path,
                               clean_reg,
                               del_user,
                               invoker_sid,
                               override_dirs,
                               extra_dirs,
                               override_sc_dirs,
                               extra_sc_dirs] {
            std::wstring err;
            const bool ok = perform_uninstall(
                target_path,
                clean_reg,
                del_user,
                0,
                invoker_sid,
                override_dirs,
                extra_dirs,
                override_sc_dirs,
                extra_sc_dirs,
                [notify_hwnd](int pct) {
                    PostMessageW(notify_hwnd, WM_APP_UNINST_PROGRESS, static_cast<WPARAM>(pct), 0);
                },
                err);
            if (!ok) {
                const std::lock_guard<std::mutex> lock(err_mutex_);
                worker_error_ = std::move(err);
            }
            PostMessageW(notify_hwnd, WM_APP_UNINST_DONE, ok ? 1 : 0, 0);
        });
    }

    void tick_progress_animation()
    {
        if (state_ != UiState::Uninstalling) {
            KillTimer(hwnd_, kAnimTimerId);
            return;
        }

        const float goal = static_cast<float>(target_progress_);
        if (displayed_progress_ < goal) {
            const float diff = goal - displayed_progress_;
            const float step = std::clamp(diff * 0.24f, 1.8f, 5.0f);
            displayed_progress_ = std::min(goal, displayed_progress_ + step);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }

        if (worker_finished_) {
            if (!worker_succeeded_) {
                KillTimer(hwnd_, kAnimTimerId);
                if (worker_.joinable()) {
                    worker_.join();
                }
                {
                    const std::lock_guard<std::mutex> lock(err_mutex_);
                    error_msg_ = worker_error_.empty() ? L"卸载遇到错误，请重试。" : worker_error_;
                }
                state_ = UiState::Confirm;
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }

            if (displayed_progress_ >= 100.0f) {
                ++finish_hold_ticks_;
                if (finish_hold_ticks_ >= 10) {
                    finish_hold_ticks_ = 0;
                    KillTimer(hwnd_, kAnimTimerId);
                    if (worker_.joinable()) {
                        worker_.join();
                    }
                    state_ = UiState::Finished;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
        }
    }

    void paint()
    {
        if (!ensure_render_target()) {
            return;
        }

        rt_->BeginDraw();

        {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, hex_color(palette_.bg_top)},
                {1.0f, hex_color(palette_.bg_bottom)},
            };
            ComPtr<ID2D1GradientStopCollection> stop_col;
            ComPtr<ID2D1LinearGradientBrush> bg_brush;
            if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 2, &stop_col))
                && SUCCEEDED(rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, kWindowHeightDip)),
                    stop_col.Get(),
                    &bg_brush))) {
                rt_->FillRectangle(D2D1::RectF(0.0f, 0.0f, kWindowWidthDip, kWindowHeightDip), bg_brush.Get());
            } else {
                rt_->Clear(hex_color(palette_.bg_top));
            }
        }

        draw_window_controls();

        if (logo_bitmap_) {
            const D2D1_RECT_F icon_rc = D2D1::RectF(218.0f, 34.0f, 282.0f, 98.0f);
            rt_->DrawBitmap(logo_bitmap_.Get(), icon_rc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        if (wordmark_geom_) {
            constexpr float target_h = 13.0f;
            const float scale = target_h / kWordmarkSvgViewHeight;
            const float target_w = kWordmarkSvgViewWidth * scale;
            const float wx = (kWindowWidthDip - target_w) * 0.5f;
            const float wy = 112.0f;
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(wx, wy));
            rt_->FillGeometry(wordmark_geom_.Get(), brush_.Get());
            rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        }

        if (state_ == UiState::Confirm) {
            if (!error_msg_.empty() && fmt_small_) {
                brush_->SetColor(hex_color(palette_.error_text));
                rt_->DrawTextW(error_msg_.c_str(),
                               static_cast<UINT32>(error_msg_.size()),
                               fmt_small_.Get(),
                               D2D1::RectF(30.0f, 130.0f, 470.0f, 150.0f),
                               brush_.Get());
            }
            draw_primary_button(L"卸载", !target_dir_.empty());
            draw_delete_user_files_checkbox(!target_dir_.empty());
            draw_target_path_display();
        } else if (state_ == UiState::Uninstalling) {
            draw_progress_view();
        } else if (state_ == UiState::Finished) {
            if (fmt_small_) {
                const std::wstring ok_tip = L"卸载完成";
                brush_->SetColor(hex_color(palette_.success_text));
                rt_->DrawTextW(ok_tip.c_str(),
                               static_cast<UINT32>(ok_tip.size()),
                               fmt_small_.Get(),
                               D2D1::RectF(150.0f, 136.0f, 350.0f, 158.0f),
                               brush_.Get());
            }
            draw_primary_button(L"完成", true);
        }

        brush_->SetColor(hex_color(palette_.window_border));
        rt_->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, kWindowWidthDip - 0.5f, kWindowHeightDip - 0.5f), 8.0f, 8.0f),
            brush_.Get(),
            1.0f);

        const HRESULT hr = rt_->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            discard_render_target();
        }
    }

    void draw_window_controls()
    {
        const D2D1_RECT_F min_rc = min_button_rect();
        if (hover_part_ == HitPart::MinButton || down_part_ == HitPart::MinButton) {
            const float a = (down_part_ == HitPart::MinButton) ? palette_.chrome_down_alpha : palette_.chrome_hover_alpha;
            brush_->SetColor(dark_mode_ ? D2D1::ColorF(1.0f, 1.0f, 1.0f, a) : D2D1::ColorF(0.0f, 0.0f, 0.0f, a));
            rt_->FillRectangle(min_rc, brush_.Get());
        }
        const float min_cx = (min_rc.left + min_rc.right) * 0.5f;
        const float min_cy = (min_rc.top + min_rc.bottom) * 0.5f;
        brush_->SetColor(hex_color(palette_.text_muted));
        rt_->DrawLine(
            D2D1::Point2F(min_cx - 5.0f, min_cy), D2D1::Point2F(min_cx + 5.0f, min_cy), brush_.Get(), 1.2f);

        const D2D1_RECT_F cls_rc = close_button_rect();
        const bool cls_enabled = (state_ != UiState::Uninstalling);
        const bool cls_hover = cls_enabled && (hover_part_ == HitPart::CloseButton || down_part_ == HitPart::CloseButton);
        if (cls_hover) {
            brush_->SetColor(hex_color(down_part_ == HitPart::CloseButton ? 0xB02517u : 0xC42B1Cu));
            rt_->FillRectangle(cls_rc, brush_.Get());
        }
        const float cls_cx = (cls_rc.left + cls_rc.right) * 0.5f;
        const float cls_cy = (cls_rc.top + cls_rc.bottom) * 0.5f;
        brush_->SetColor(cls_hover ? D2D1::ColorF(D2D1::ColorF::White)
                                   : hex_color(palette_.text_muted, cls_enabled ? 1.0f : 0.35f));
        rt_->DrawLine(D2D1::Point2F(cls_cx - 4.5f, cls_cy - 4.5f),
                      D2D1::Point2F(cls_cx + 4.5f, cls_cy + 4.5f),
                      brush_.Get(),
                      1.2f);
        rt_->DrawLine(D2D1::Point2F(cls_cx + 4.5f, cls_cy - 4.5f),
                      D2D1::Point2F(cls_cx - 4.5f, cls_cy + 4.5f),
                      brush_.Get(),
                      1.2f);
    }

    void draw_primary_button(const wchar_t *label, bool enabled)
    {
        const D2D1_RECT_F rc = primary_button_rect();
        const D2D1_ROUNDED_RECT rrc = D2D1::RoundedRect(rc, 10.0f, 10.0f);

        if (!enabled) {
            brush_->SetColor(hex_color(palette_.sec_btn_bg));
        } else {
            uint32_t fill_hex = palette_.accent;
            if (down_part_ == HitPart::PrimaryButton) {
                fill_hex = palette_.accent_down;
            } else if (hover_part_ == HitPart::PrimaryButton) {
                fill_hex = palette_.accent_hover;
            }
            brush_->SetColor(hex_color(fill_hex));
        }
        rt_->FillRoundedRectangle(rrc, brush_.Get());

        if (fmt_primary_btn_ && label != nullptr) {
            brush_->SetColor(enabled ? D2D1::ColorF(D2D1::ColorF::White) : hex_color(palette_.text_muted, 0.5f));
            rt_->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)), fmt_primary_btn_.Get(), rc, brush_.Get());
        }
    }

    void draw_delete_user_files_checkbox(bool enabled)
    {
        const UINT32 label_len = static_cast<UINT32>(std::wcslen(kDeleteUserFilesLabel));
        const float text_w = measure_delete_checkbox_text_width();
        const float total_w = kCheckboxBoxSizeDip + kCheckboxGapDip + text_w;
        const float start_x = (kWindowWidthDip - total_w) * 0.5f;
        const D2D1_RECT_F box_rc = D2D1::RectF(start_x,
                                               kCheckboxCenterYDip - kCheckboxBoxSizeDip * 0.5f,
                                               start_x + kCheckboxBoxSizeDip,
                                               kCheckboxCenterYDip + kCheckboxBoxSizeDip * 0.5f);
        const D2D1_ROUNDED_RECT box_rrc = D2D1::RoundedRect(box_rc, 4.5f, 4.5f);

        const bool hovered = enabled && (hover_part_ == HitPart::DeleteUserFilesCheckbox);
        const bool pressed = enabled && (down_part_ == HitPart::DeleteUserFilesCheckbox);

        if (delete_user_files_) {
            uint32_t fill_hex = palette_.accent;
            if (!enabled) {
                fill_hex = palette_.sec_btn_bg;
            } else if (pressed) {
                fill_hex = palette_.accent_down;
            } else if (hovered) {
                fill_hex = palette_.accent_hover;
            }
            brush_->SetColor(hex_color(fill_hex));
            rt_->FillRoundedRectangle(box_rrc, brush_.Get());

            ComPtr<ID2D1PathGeometry> check_geom;
            if (d2d_factory_ && SUCCEEDED(d2d_factory_->CreatePathGeometry(&check_geom))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(check_geom->Open(&sink))) {
                    sink->BeginFigure(
                        D2D1::Point2F(box_rc.left + 4.3f, box_rc.top + 9.3f), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(box_rc.left + 7.7f, box_rc.top + 12.7f));
                    sink->AddLine(D2D1::Point2F(box_rc.left + 13.7f, box_rc.top + 5.7f));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    if (SUCCEEDED(sink->Close())) {
                        brush_->SetColor(enabled ? D2D1::ColorF(D2D1::ColorF::White)
                                                 : hex_color(palette_.text_muted, 0.5f));
                        rt_->DrawGeometry(check_geom.Get(), brush_.Get(), 1.85f, round_stroke_.Get());
                    }
                }
            }
        } else {
            brush_->SetColor(hex_color(hovered ? palette_.sec_btn_hover : palette_.input_bg));
            rt_->FillRoundedRectangle(box_rrc, brush_.Get());
            brush_->SetColor(hex_color((hovered || pressed) ? palette_.accent : palette_.sec_btn_border));
            rt_->DrawRoundedRectangle(box_rrc, brush_.Get(), 1.25f);
        }

        if (fmt_label_left_) {
            brush_->SetColor(enabled ? hex_color(palette_.text_primary) : hex_color(palette_.text_muted, 0.5f));
            const D2D1_RECT_F text_rc = D2D1::RectF(box_rc.right + kCheckboxGapDip,
                                                    kCheckboxCenterYDip - 12.0f,
                                                    box_rc.right + kCheckboxGapDip + text_w + 6.0f,
                                                    kCheckboxCenterYDip + 12.0f);
            rt_->DrawTextW(kDeleteUserFilesLabel, label_len, fmt_label_left_.Get(), text_rc, brush_.Get());
        }
    }

    void draw_target_path_display()
    {
        if (fmt_label_left_) {
            const wchar_t *caption = L"安装位置";
            brush_->SetColor(hex_color(palette_.text_muted));
            rt_->DrawTextW(caption,
                           static_cast<UINT32>(std::wcslen(caption)),
                           fmt_label_left_.Get(),
                           D2D1::RectF(38.0f, 250.0f, 200.0f, 270.0f),
                           brush_.Get());
        }

        const D2D1_RECT_F box_rc = path_display_rect();
        const D2D1_ROUNDED_RECT box_rrc = D2D1::RoundedRect(box_rc, 8.0f, 8.0f);
        brush_->SetColor(hex_color(palette_.input_bg));
        rt_->FillRoundedRectangle(box_rrc, brush_.Get());
        brush_->SetColor(hex_color(palette_.input_border));
        rt_->DrawRoundedRectangle(box_rrc, brush_.Get(), 1.0f);

        if (fmt_path_left_) {
            const std::wstring shown = target_dir_.empty() ? L"未找到安装路径" : target_dir_;
            brush_->SetColor(hex_color(target_dir_.empty() ? palette_.text_muted : palette_.text_primary));
            rt_->DrawTextW(shown.c_str(),
                           static_cast<UINT32>(shown.size()),
                           fmt_path_left_.Get(),
                           D2D1::RectF(box_rc.left + 12.0f, box_rc.top, box_rc.right - 12.0f, box_rc.bottom),
                           brush_.Get());
        }
    }

    void draw_progress_view()
    {
        const int pct_int = std::clamp(static_cast<int>(std::lround(displayed_progress_)), 0, 100);
        const std::wstring pct_str = std::to_wstring(pct_int) + L"%";

        if (fmt_percent_) {
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->DrawTextW(pct_str.c_str(),
                           static_cast<UINT32>(pct_str.size()),
                           fmt_percent_.Get(),
                           D2D1::RectF(150.0f, 156.0f, 350.0f, 194.0f),
                           brush_.Get());
        }

        const D2D1_RECT_F bar_rc = progress_bar_rect();
        const float radius = (bar_rc.bottom - bar_rc.top) * 0.5f;
        brush_->SetColor(hex_color(palette_.progress_track));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(bar_rc, radius, radius), brush_.Get());

        const float ratio = std::clamp(displayed_progress_ / 100.0f, 0.0f, 1.0f);
        if (ratio > 0.002f) {
            const float total_w = bar_rc.right - bar_rc.left;
            const float fill_w = std::max(radius * 2.0f, total_w * ratio);
            const D2D1_RECT_F fill_rc = D2D1::RectF(bar_rc.left, bar_rc.top, bar_rc.left + fill_w, bar_rc.bottom);

            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, hex_color(palette_.accent)},
                {1.0f, hex_color(palette_.progress_fill_end)},
            };
            ComPtr<ID2D1GradientStopCollection> stop_col;
            ComPtr<ID2D1LinearGradientBrush> prog_brush;
            if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 2, &stop_col))
                && SUCCEEDED(rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(bar_rc.left, bar_rc.top), D2D1::Point2F(bar_rc.right, bar_rc.top)),
                    stop_col.Get(),
                    &prog_brush))) {
                rt_->FillRoundedRectangle(D2D1::RoundedRect(fill_rc, radius, radius), prog_brush.Get());
            } else {
                brush_->SetColor(hex_color(palette_.accent));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(fill_rc, radius, radius), brush_.Get());
            }
        }

        if (fmt_small_) {
            const wchar_t *status_str = L"正在卸载，请稍候...";
            brush_->SetColor(hex_color(palette_.text_muted));
            rt_->DrawTextW(status_str,
                           static_cast<UINT32>(std::wcslen(status_str)),
                           fmt_small_.Get(),
                           D2D1::RectF(100.0f, 224.0f, 400.0f, 248.0f),
                           brush_.Get());
        }
    }

    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg) {
        case WM_NCCALCSIZE:
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            paint();
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_SIZE:
            if (rt_ && wp != SIZE_MINIMIZED) {
                rt_->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_DPICHANGED: {
            dpi_ = static_cast<float>(HIWORD(wp));
            const auto *suggested = reinterpret_cast<const RECT *>(lp);
            if (suggested != nullptr) {
                SetWindowPos(hwnd_,
                             nullptr,
                             suggested->left,
                             suggested->top,
                             dip_to_px(kWindowWidthDip),
                             dip_to_px(kWindowHeightDip),
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (rt_) {
                rt_->SetDpi(dpi_, dpi_);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                rt_->Resize(D2D1::SizeU(
                    static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                    static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top))));
                logo_bitmap_.Reset();
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                const bool hand = (hover_part_ == HitPart::PrimaryButton
                                   || hover_part_ == HitPart::DeleteUserFilesCheckbox);
                SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE: {
            if (!tracking_mouse_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd_;
                TrackMouseEvent(&tme);
                tracking_mouse_ = true;
            }
            const D2D1_POINT_2F pt = px_to_dip(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            const HitPart next = hit_test_dip(pt);
            if (next != hover_part_) {
                hover_part_ = next;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            tracking_mouse_ = false;
            if (hover_part_ != HitPart::None) {
                hover_part_ = HitPart::None;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const D2D1_POINT_2F pt = px_to_dip(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            const HitPart part = hit_test_dip(pt);
            if (part != HitPart::None) {
                down_part_ = part;
                SetCapture(hwnd_);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            ReleaseCapture();
            SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }

        case WM_LBUTTONUP: {
            if (GetCapture() == hwnd_) {
                ReleaseCapture();
            }
            const D2D1_POINT_2F pt = px_to_dip(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            const HitPart up_part = hit_test_dip(pt);
            const HitPart pressed = down_part_;
            down_part_ = HitPart::None;
            hover_part_ = up_part;
            InvalidateRect(hwnd_, nullptr, FALSE);

            if (pressed != HitPart::None && pressed == up_part) {
                if (pressed == HitPart::MinButton) {
                    ShowWindow(hwnd_, SW_MINIMIZE);
                } else if (pressed == HitPart::CloseButton) {
                    if (state_ != UiState::Uninstalling) {
                        DestroyWindow(hwnd_);
                    }
                } else if (pressed == HitPart::DeleteUserFilesCheckbox) {
                    if (state_ == UiState::Confirm && !target_dir_.empty()) {
                        delete_user_files_ = !delete_user_files_;
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    }
                } else if (pressed == HitPart::PrimaryButton) {
                    if (state_ == UiState::Confirm) {
                        start_uninstall();
                    } else if (state_ == UiState::Finished) {
                        DestroyWindow(hwnd_);
                    }
                }
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (wp == VK_RETURN) {
                if (state_ == UiState::Confirm && !target_dir_.empty()) {
                    start_uninstall();
                    return 0;
                }
                if (state_ == UiState::Finished) {
                    DestroyWindow(hwnd_);
                    return 0;
                }
            } else if (wp == VK_SPACE && state_ == UiState::Confirm && !target_dir_.empty()) {
                delete_user_files_ = !delete_user_files_;
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            } else if (wp == VK_ESCAPE && state_ != UiState::Uninstalling) {
                DestroyWindow(hwnd_);
                return 0;
            }
            break;

        case WM_TIMER:
            if (wp == kAnimTimerId) {
                tick_progress_animation();
                return 0;
            }
            break;

        case WM_APP_UNINST_PROGRESS: {
            const int pct = std::clamp(static_cast<int>(wp), 0, 100);
            if (pct > target_progress_) {
                target_progress_ = pct;
            }
            return 0;
        }

        case WM_APP_UNINST_DONE:
            worker_succeeded_ = (wp != 0);
            worker_finished_ = true;
            if (worker_succeeded_) {
                target_progress_ = 100;
            }
            tick_progress_animation();
            return 0;

        case WM_CLOSE:
            if (state_ == UiState::Uninstalling) {
                return 0;
            }
            DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd_, kAnimTimerId);
            if (from_temp_ && !skip_self_cleanup_) {
                schedule_self_temp_cleanup(exe_path_);
            }
            PostQuitMessage(0);
            return 0;

        default:
            break;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

private:
    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;

    bool dark_mode_ = true;
    ThemePalette palette_{};
    UiState state_ = UiState::Confirm;
    HitPart hover_part_ = HitPart::None;
    HitPart down_part_ = HitPart::None;
    bool tracking_mouse_ = false;

    std::wstring target_dir_;
    bool auto_start_ = false;
    bool from_temp_ = false;
    bool no_registry_ = false;
    bool delete_user_files_ = false;
    std::wstring invoker_user_sid_;
    std::vector<fs::path> override_user_data_dirs_;
    std::vector<fs::path> extra_user_data_dirs_;
    std::vector<fs::path> override_shortcut_dirs_;
    std::vector<fs::path> extra_shortcut_dirs_;
    bool skip_self_cleanup_ = false;
    std::wstring exe_path_;
    std::wstring error_msg_;

    float displayed_progress_ = 0.0f;
    int target_progress_ = 0;
    int finish_hold_ticks_ = 0;
    bool worker_finished_ = false;
    bool worker_succeeded_ = false;
    std::mutex err_mutex_;
    std::wstring worker_error_;
    std::thread worker_;

    ComPtr<ID2D1Factory> d2d_factory_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> round_stroke_;
    ComPtr<ID2D1PathGeometry> wordmark_geom_;
    ComPtr<ID2D1Bitmap> logo_bitmap_;
    UINT logo_bitmap_px_ = 0;

    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> fmt_primary_btn_;
    ComPtr<IDWriteTextFormat> fmt_small_;
    ComPtr<IDWriteTextFormat> fmt_label_left_;
    ComPtr<IDWriteTextFormat> fmt_path_left_;
    ComPtr<IDWriteTextFormat> fmt_percent_;
    ComPtr<IWICImagingFactory> wic_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    int argc = 0;
    UninstallCliOptions opts{};

    if (LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--silent" || arg == L"/S") {
                opts.silent = true;
            } else if (arg == L"--no-registry") {
                opts.no_registry = true;
            } else if (arg == L"--from-temp") {
                opts.from_temp = true;
            } else if (arg == L"--autostart") {
                opts.auto_start = true;
            } else if (arg == L"--verify-window") {
                opts.verify_window = true;
            } else if (arg == L"--delete-user-files") {
                opts.delete_user_files = true;
            } else if (arg == L"--uninstall-target" && i + 1 < argc) {
                opts.target_dir = trim_path_input(argv[++i]);
            } else if (arg == L"--waiter-pid" && i + 1 < argc) {
                opts.waiter_pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
            } else if (arg == L"--user-sid" && i + 1 < argc) {
                opts.invoker_user_sid = trim_path_input(argv[++i]);
            } else if (arg == L"--user-data-dir" && i + 1 < argc) {
                const std::wstring dir = trim_path_input(argv[++i]);
                if (!dir.empty()) {
                    opts.override_user_data_dirs.emplace_back(dir);
                }
            } else if (arg == L"--extra-user-dir" && i + 1 < argc) {
                const std::wstring dir = trim_path_input(argv[++i]);
                if (!dir.empty()) {
                    opts.extra_user_data_dirs.emplace_back(dir);
                }
            } else if (arg == L"--shortcut-dir" && i + 1 < argc) {
                const std::wstring dir = trim_path_input(argv[++i]);
                if (!dir.empty()) {
                    opts.override_shortcut_dirs.emplace_back(dir);
                }
            } else if (arg == L"--extra-shortcut-dir" && i + 1 < argc) {
                const std::wstring dir = trim_path_input(argv[++i]);
                if (!dir.empty()) {
                    opts.extra_shortcut_dirs.emplace_back(dir);
                }
            }
        }
        LocalFree(argv);
    }

    const std::wstring target_dir = resolve_uninstall_target_dir(opts.target_dir);
    const std::wstring self_exe = current_executable_path();

    // 若当前直接从待卸载目录内的 uninstall.exe 启动，先自动克隆到 %TEMP% 再运行，解除文件占用
    if (!opts.verify_window && !opts.from_temp && !target_dir.empty()
        && is_exe_inside_dir(fs::path(self_exe), fs::path(target_dir))) {
        int child_code = 0;
        if (relaunch_from_temp_clone(target_dir, opts, child_code)) {
            if (SUCCEEDED(co_hr)) {
                CoUninitialize();
            }
            return child_code;
        }
    }

    int exit_code = 0;
    if (opts.silent) {
        std::wstring err;
        const bool ok = perform_uninstall(fs::path(target_dir),
                                          !opts.no_registry,
                                          opts.delete_user_files,
                                          opts.waiter_pid,
                                          opts.invoker_user_sid,
                                          opts.override_user_data_dirs,
                                          opts.extra_user_data_dirs,
                                          opts.override_shortcut_dirs,
                                          opts.extra_shortcut_dirs,
                                          [](int) {},
                                          err);
        exit_code = ok ? 0 : 2;
        if (opts.from_temp && opts.waiter_pid == 0) {
            // 仅在直接以 --from-temp 独立运行且无同步等待父进程代清理时后台自删
            schedule_self_temp_cleanup(self_exe);
        }
    } else if (opts.verify_window) {
        UninstallerWindow app(hInstance, target_dir, opts);
        if (!app.init_and_show(SW_HIDE)) {
            exit_code = 1;
        } else {
            exit_code = app.verify_window_geometry();
        }
    } else {
        UninstallerWindow app(hInstance, target_dir, opts);
        if (!app.init_and_show(nCmdShow)) {
            exit_code = 1;
        } else {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            exit_code = static_cast<int>(msg.wParam);
        }
    }

    if (SUCCEEDED(co_hr)) {
        CoUninitialize();
    }
    return exit_code;
}
