// playfast 纯原生 Win32 + Direct2D 单文件自解压安装器（零 Qt 依赖，完全符合 LGPLv3 协议）。
//
// 界面流程：
//   1. Ready          : 顶部客户端图标 + PLAYFAST 品牌标识，正中央“安装”按钮，底部默认安装路径输入框 + “浏览...”选择按钮
//   2. ConfirmCloseApp: 若检测到电脑上已有 playfast 正在运行，弹出居中确认卡片询问是否关闭（是 -> 关闭并继续安装；否 -> 退出安装程序）
//   3. Installing     : 切换为居中百分比数字与圆角平滑进度条，后台线程流式固实解压、校验 CRC32、写入卸载清单与控制面板注册表项
//   4. Finished       : 进度达 100% 后切换为正中央“完成”按钮 + “添加桌面快捷方式”勾选框

#include "archive_format.h"
#include "ui_common.h"
#include "../../core/src/win/firewall_util.h"

#include <aclapi.h>
#include <compressapi.h>
#include <sddl.h>
#include <shobjidl.h>
#include <winsvc.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#ifndef PF_VERSION_STRING
#  define PF_VERSION_STRING "0.1.0"
#endif

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace pf::inst;
using namespace pf::ui;

constexpr UINT WM_APP_INSTALL_PROGRESS = WM_APP + 10; // wParam = 0..100
constexpr UINT WM_APP_INSTALL_DONE = WM_APP + 11;     // wParam = 1(ok) / 0(fail)
constexpr UINT_PTR kAnimTimerId = 1;

constexpr const wchar_t *kWindowsServiceName = L"PlayfastService";
constexpr const wchar_t *kDefaultPlayfastExeName = L"playfast.exe";
constexpr const wchar_t *kTrayWindowClassName = L"PlayfastTrayMessageWindowClass";

std::wstring to_lower_wstring(std::wstring s)
{
    for (wchar_t &c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::wstring normalize_lower_file_path(const fs::path &p)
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

std::wstring quote_cli_arg(const std::wstring &arg)
{
    std::wstring out = L"\"";
    out += arg;
    if (!out.empty() && out.back() == L'\\') {
        out.push_back(L'\\');
    }
    out.push_back(L'"');
    return out;
}

bool is_playfast_service_running()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return false;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_QUERY_STATUS);
    if (svc == nullptr) {
        CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    const BOOL ok = QueryServiceStatusEx(
        svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok != FALSE && ssp.dwCurrentState != SERVICE_STOPPED;
}

void stop_playfast_service_if_running()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc != nullptr) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD needed = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
            && ssp.dwCurrentState != SERVICE_STOPPED) {
            SERVICE_STATUS status{};
            ControlService(svc, SERVICE_CONTROL_STOP, &status);
            for (int i = 0; i < 40; ++i) {
                if (!QueryServiceStatusEx(
                        svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
                    || ssp.dwCurrentState == SERVICE_STOPPED) {
                    break;
                }
                Sleep(150);
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

struct RunningPlayfastState {
    bool any_running = false;
    bool needs_elevation_to_stop = false;
    std::vector<DWORD> pids;
};

RunningPlayfastState inspect_running_playfast(const fs::path &target_dir, const std::wstring &custom_watch_exe)
{
    RunningPlayfastState state{};
    const bool use_custom = !custom_watch_exe.empty();
    const std::wstring watch_lower = to_lower_wstring(use_custom ? custom_watch_exe : kDefaultPlayfastExeName);
    const std::wstring self_exe_lower = normalize_lower_file_path(fs::path(current_executable_path()));
    const std::wstring target_prefix =
        (!use_custom && !target_dir.empty()) ? normalize_lower_dir_prefix(target_dir) : std::wstring{};
    const bool elevated = is_process_elevated();

    if (!use_custom && is_playfast_service_running()) {
        state.any_running = true;
        if (!elevated) {
            state.needs_elevation_to_stop = true;
        }
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return state;
    }

    const DWORD self_pid = GetCurrentProcessId();
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);

    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == self_pid) {
                continue;
            }
            const std::wstring exe_name_lower = to_lower_wstring(pe.szExeFile);
            const bool name_matches = (exe_name_lower == watch_lower);
            if (!name_matches && target_prefix.empty()) {
                continue;
            }

            HANDLE qproc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (qproc == nullptr) {
                if (name_matches && GetLastError() == ERROR_ACCESS_DENIED) {
                    state.any_running = true;
                    state.pids.push_back(pe.th32ProcessID);
                    if (!elevated) {
                        state.needs_elevation_to_stop = true;
                    }
                }
                continue;
            }

            DWORD exit_code = 0;
            if (GetExitCodeProcess(qproc, &exit_code) && exit_code != STILL_ACTIVE) {
                CloseHandle(qproc);
                continue;
            }

            wchar_t img_buf[2048]{};
            DWORD img_len = static_cast<DWORD>(std::size(img_buf));
            bool is_self_image = false;
            bool in_target_dir = false;
            if (QueryFullProcessImageNameW(qproc, 0, img_buf, &img_len) && img_len > 0) {
                std::wstring img_lower(img_buf, img_len);
                for (wchar_t &c : img_lower) {
                    if (c == L'/') {
                        c = L'\\';
                    }
                    c = static_cast<wchar_t>(std::towlower(c));
                }
                if (!self_exe_lower.empty() && img_lower == self_exe_lower) {
                    is_self_image = true;
                }
                if (!target_prefix.empty() && img_lower.size() > target_prefix.size()
                    && img_lower.compare(0, target_prefix.size(), target_prefix) == 0) {
                    in_target_dir = true;
                }
            }
            CloseHandle(qproc);

            if (is_self_image || (!name_matches && !in_target_dir)) {
                continue;
            }

            state.any_running = true;
            state.pids.push_back(pe.th32ProcessID);

            if (!elevated) {
                HANDLE tproc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (tproc == nullptr) {
                    if (GetLastError() == ERROR_ACCESS_DENIED) {
                        state.needs_elevation_to_stop = true;
                    }
                } else {
                    CloseHandle(tproc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return state;
}

struct GracefulCloseEnumCtx {
    const std::set<DWORD> *target_pids = nullptr;
    const std::set<DWORD> *tray_pids = nullptr;
};

BOOL CALLBACK post_close_to_non_tray_windows_proc(HWND hwnd, LPARAM lp)
{
    const auto *ctx = reinterpret_cast<const GracefulCloseEnumCtx *>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (ctx->target_pids == nullptr || ctx->target_pids->count(pid) == 0) {
        return TRUE;
    }
    if (ctx->tray_pids != nullptr && ctx->tray_pids->count(pid) != 0) {
        return TRUE;
    }
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0
        && std::wcscmp(cls, L"PlayfastNativeInstallerWnd") == 0) {
        return TRUE;
    }
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

void close_user_accessible_playfast_processes(const fs::path &target_dir, const std::wstring &custom_watch_exe)
{
    const RunningPlayfastState initial = inspect_running_playfast(target_dir, custom_watch_exe);
    if (initial.pids.empty()) {
        return;
    }

    const std::set<DWORD> pid_set(initial.pids.begin(), initial.pids.end());
    std::set<DWORD> tray_pids;

    if (custom_watch_exe.empty()) {
        HWND tray_hwnd = nullptr;
        while ((tray_hwnd = FindWindowExW(nullptr, tray_hwnd, kTrayWindowClassName, nullptr)) != nullptr) {
            DWORD wnd_pid = 0;
            GetWindowThreadProcessId(tray_hwnd, &wnd_pid);
            if (pid_set.count(wnd_pid) != 0) {
                tray_pids.insert(wnd_pid);
                PostMessageW(tray_hwnd, WM_CLOSE, 0, 0);
            }
        }
    }

    GracefulCloseEnumCtx enum_ctx{&pid_set, &tray_pids};
    EnumWindows(&post_close_to_non_tray_windows_proc, reinterpret_cast<LPARAM>(&enum_ctx));

    for (int i = 0; i < 7; ++i) {
        Sleep(50);
        if (inspect_running_playfast(target_dir, custom_watch_exe).pids.empty()) {
            return;
        }
    }

    const RunningPlayfastState rem = inspect_running_playfast(target_dir, custom_watch_exe);
    std::vector<HANDLE> to_wait;
    for (DWORD pid : rem.pids) {
        HANDLE proc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (proc != nullptr) {
            TerminateProcess(proc, 0);
            to_wait.push_back(proc);
        }
    }
    for (HANDLE proc : to_wait) {
        WaitForSingleObject(proc, 2500);
        CloseHandle(proc);
    }
}

void stop_all_playfast_instances(const fs::path &target_dir, const std::wstring &custom_watch_exe)
{
    if (custom_watch_exe.empty()) {
        stop_playfast_service_if_running();
    }
    close_user_accessible_playfast_processes(target_dir, custom_watch_exe);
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

std::wstring resolve_default_install_dir()
{
    // 1. 若此前已安装过，优先沿用注册表中记录的安装目录（方便覆盖升级）
    wchar_t saved_dir[1024]{};
    DWORD saved_bytes = sizeof(saved_dir);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     kAppRegSubkey,
                     L"InstallDir",
                     RRF_RT_REG_SZ,
                     nullptr,
                     saved_dir,
                     &saved_bytes) == ERROR_SUCCESS
        && saved_dir[0] != L'\0') {
        return saved_dir;
    }

    saved_bytes = sizeof(saved_dir);
    if (RegGetValueW(HKEY_LOCAL_MACHINE,
                     kUninstallRegSubkey,
                     L"InstallLocation",
                     RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     nullptr,
                     saved_dir,
                     &saved_bytes) == ERROR_SUCCESS
        && saved_dir[0] != L'\0') {
        return saved_dir;
    }

    // 2. 默认安装到系统程序目录 %ProgramFiles%\playfast（安装阶段提权一次，默认自动注册并启动 PlayfastService）
    PWSTR known_path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &known_path))
        && known_path != nullptr) {
        fs::path p(known_path);
        CoTaskMemFree(known_path);
        p /= L"playfast";
        return p.lexically_normal().wstring();
    }

    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, KF_FLAG_CREATE, nullptr, &known_path))
        && known_path != nullptr) {
        fs::path p(known_path);
        CoTaskMemFree(known_path);
        p /= L"playfast";
        return p.lexically_normal().wstring();
    }

    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known_path))
        && known_path != nullptr) {
        fs::path p(known_path);
        CoTaskMemFree(known_path);
        p = p / L"Programs" / L"playfast";
        return p.lexically_normal().wstring();
    }

    return L"C:\\playfast";
}

enum class WriteProbeResult {
    Ok,
    AccessDenied,
    InvalidPath,
};

WriteProbeResult probe_directory_writable(const fs::path &target_dir)
{
    if (target_dir.empty() || !target_dir.is_absolute() || !target_dir.has_root_name()) {
        return WriteProbeResult::InvalidPath;
    }

    std::error_code ec;
    fs::create_directories(target_dir, ec);
    if (ec) {
        if (ec.value() == ERROR_ACCESS_DENIED) {
            return WriteProbeResult::AccessDenied;
        }
        return WriteProbeResult::InvalidPath;
    }

    const fs::path probe_file = target_dir / (L".pf_inst_probe_" + std::to_wstring(GetCurrentProcessId()));
    HANDLE h = CreateFileW(probe_file.c_str(),
                           GENERIC_WRITE,
                           0,
                           nullptr,
                           CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            return WriteProbeResult::AccessDenied;
        }
        return WriteProbeResult::InvalidPath;
    }
    CloseHandle(h);
    return WriteProbeResult::Ok;
}

bool decompress_chunk_data(ChunkAlgo algo,
                           const uint8_t *src,
                           size_t src_size,
                           size_t expected_raw_size,
                           std::vector<uint8_t> &out)
{
    if (algo == ChunkAlgo::None) {
        if (src_size != expected_raw_size) {
            return false;
        }
        out.assign(src, src + src_size);
        return true;
    }

    const DWORD win_algo = (algo == ChunkAlgo::Lzms) ? COMPRESS_ALGORITHM_LZMS : COMPRESS_ALGORITHM_XPRESS_HUFF;
    DECOMPRESSOR_HANDLE dec = nullptr;
    if (!CreateDecompressor(win_algo, nullptr, &dec)) {
        return false;
    }
    out.resize(expected_raw_size);
    SIZE_T actual_raw = 0;
    const BOOL ok = Decompress(dec, src, src_size, out.data(), out.size(), &actual_raw);
    CloseDecompressor(dec);
    return ok && actual_raw == expected_raw_size;
}

bool read_exact_at(HANDLE file, uint64_t offset, void *dst, size_t len)
{
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(file, li, nullptr, FILE_BEGIN)) {
        return false;
    }
    auto *p = static_cast<uint8_t *>(dst);
    size_t remaining = len;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 16u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(file, p, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        p += got;
        remaining -= got;
    }
    return true;
}

bool probe_embedded_archive(const std::wstring &exe_path, ArchiveTrailer &out_trailer)
{
    HANDLE h = CreateFileW(
        exe_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(h, &file_size) || static_cast<uint64_t>(file_size.QuadPart) <= sizeof(ArchiveTrailer) + 1024u) {
        CloseHandle(h);
        return false;
    }
    const uint64_t total_size = static_cast<uint64_t>(file_size.QuadPart);
    ArchiveTrailer tr{};
    const bool read_ok = read_exact_at(h, total_size - sizeof(ArchiveTrailer), &tr, sizeof(ArchiveTrailer));
    CloseHandle(h);
    if (!read_ok || !has_trailer_magic(tr.magic) || tr.version != kArchiveFormatVersion) {
        return false;
    }
    const uint32_t expected_crc = crc32_compute(&tr, sizeof(ArchiveTrailer) - sizeof(uint32_t));
    if (expected_crc != tr.trailer_crc32) {
        return false;
    }
    if (tr.payload_offset < 1024u
        || tr.index_offset < tr.payload_offset
        || tr.index_stored_size == 0
        || tr.index_raw_size == 0
        || tr.index_raw_size > 128u * 1024u * 1024u
        || tr.index_offset + tr.index_stored_size + sizeof(ArchiveTrailer) != total_size) {
        return false;
    }
    out_trailer = tr;
    return true;
}

HANDLE open_output_file_with_retry(const fs::path &file_path)
{
    std::error_code ec;
    if (file_path.has_parent_path()) {
        fs::create_directories(file_path.parent_path(), ec);
    }
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (attempt > 0) {
            const DWORD attrs = GetFileAttributesW(file_path.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
                SetFileAttributesW(file_path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
            Sleep(150);
        }
        HANDLE h = CreateFileW(
            file_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            return h;
        }
        if (GetLastError() != ERROR_SHARING_VIOLATION && GetLastError() != ERROR_LOCK_VIOLATION) {
            break;
        }
    }
    return INVALID_HANDLE_VALUE;
}

bool create_shell_shortcut(const fs::path &lnk_path,
                           const fs::path &target_exe,
                           const fs::path &working_dir,
                           const wchar_t *description)
{
    ScopedComInit com_guard;
    std::error_code ec;
    if (lnk_path.has_parent_path()) {
        fs::create_directories(lnk_path.parent_path(), ec);
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return false;
    }
    link->SetPath(target_exe.c_str());
    link->SetWorkingDirectory(working_dir.c_str());
    link->SetIconLocation(target_exe.c_str(), 0);
    if (description != nullptr) {
        link->SetDescription(description);
    }
    ComPtr<IPersistFile> persist;
    if (FAILED(link.As(&persist))) {
        return false;
    }
    const bool saved = SUCCEEDED(persist->Save(lnk_path.c_str(), TRUE));
    if (saved) {
        SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, lnk_path.c_str(), nullptr);
    }
    return saved;
}

void create_desktop_shortcut(const fs::path &target_dir, bool only_if_exists = false)
{
    const fs::path main_exe = target_dir / L"playfast.exe";
    std::error_code ec;
    if (!fs::is_regular_file(main_exe, ec)) {
        return;
    }
    PWSTR desktop_dir = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop_dir)) && desktop_dir != nullptr) {
        const fs::path lnk = fs::path(desktop_dir) / L"playfast.lnk";
        CoTaskMemFree(desktop_dir);
        if (only_if_exists && !fs::is_regular_file(lnk, ec)) {
            return;
        }
        create_shell_shortcut(lnk, main_exe, target_dir, L"playfast 远程桌面");
    }
}

void reg_set_sz(HKEY hkey, const wchar_t *name, const std::wstring &val)
{
    RegSetValueExW(hkey,
                   name,
                   0,
                   REG_SZ,
                   reinterpret_cast<const BYTE *>(val.c_str()),
                   static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
}

void reg_set_dword(HKEY hkey, const wchar_t *name, DWORD val)
{
    RegSetValueExW(hkey, name, 0, REG_DWORD, reinterpret_cast<const BYTE *>(&val), sizeof(val));
}

// 注册开始菜单快捷方式、应用安装路径以及 Windows“控制面板\程序\程序和功能”卸载项
void register_installation_and_control_panel(const fs::path &target_dir, uint64_t total_installed_bytes)
{
    const fs::path norm_dir = target_dir.lexically_normal();
    const fs::path main_exe = norm_dir / L"playfast.exe";
    const fs::path uninst_exe = norm_dir / L"uninstall.exe";

    std::error_code ec;
    if (fs::is_regular_file(main_exe, ec)) {
        PWSTR programs_dir = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs_dir)) && programs_dir != nullptr) {
            const fs::path lnk = fs::path(programs_dir) / L"playfast.lnk";
            CoTaskMemFree(programs_dir);
            create_shell_shortcut(lnk, main_exe, norm_dir, L"playfast 远程桌面");
        }
    }

    const std::wstring dir_str = norm_dir.wstring();
    const std::wstring ver_str = utf8_to_wide(PF_VERSION_STRING);

    // 1. 记录应用级路径配置
    HKEY app_key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        kAppRegSubkey,
                        0,
                        nullptr,
                        0,
                        KEY_WRITE,
                        nullptr,
                        &app_key,
                        nullptr) == ERROR_SUCCESS) {
        reg_set_sz(app_key, L"InstallDir", dir_str);
        reg_set_sz(app_key, L"Version", ver_str);
        RegCloseKey(app_key);
    }

    // 2. 写入 Windows 控制面板“程序和功能” / 设置“已安装的应用”注册表项
    //    若以管理员权限安装到系统目录（如 Program Files），写入 HKLM 并清理同用户的 HKCU 重复项；否则写入 HKCU。
    const bool use_hklm = is_process_elevated() && !is_path_under_user_profile(norm_dir);
    const HKEY primary_root = use_hklm ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;

    HKEY uninst_key = nullptr;
    if (RegCreateKeyExW(primary_root,
                        kUninstallRegSubkey,
                        0,
                        nullptr,
                        0,
                        KEY_WRITE | KEY_WOW64_64KEY,
                        nullptr,
                        &uninst_key,
                        nullptr) == ERROR_SUCCESS) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t date_buf[16]{};
        std::swprintf(date_buf, std::size(date_buf), L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);

        const std::wstring icon_str = main_exe.wstring() + L",0";
        const std::wstring uninst_cmd = L"\"" + uninst_exe.wstring() + L"\"";
        const std::wstring quiet_cmd = uninst_cmd + L" --silent";
        const DWORD est_kib = static_cast<DWORD>(
            std::min<uint64_t>(0x7FFFFFFFu, std::max<uint64_t>(1u, total_installed_bytes / 1024u)));

        reg_set_sz(uninst_key, L"DisplayName", L"playfast");
        reg_set_sz(uninst_key, L"DisplayVersion", ver_str);
        reg_set_sz(uninst_key, L"Publisher", L"playfast");
        reg_set_sz(uninst_key, L"DisplayIcon", icon_str);
        reg_set_sz(uninst_key, L"InstallLocation", dir_str);
        reg_set_sz(uninst_key, L"InstallDate", date_buf);
        reg_set_sz(uninst_key, L"UninstallString", uninst_cmd);
        reg_set_sz(uninst_key, L"QuietUninstallString", quiet_cmd);
        reg_set_dword(uninst_key, L"EstimatedSize", est_kib);
        reg_set_dword(uninst_key, L"NoModify", 1u);
        reg_set_dword(uninst_key, L"NoRepair", 1u);
        RegCloseKey(uninst_key);
    }

    if (use_hklm) {
        RegDeleteKeyExW(HKEY_CURRENT_USER, kUninstallRegSubkey, KEY_WOW64_64KEY, 0);
    }

    // 3. 管理员安装模式下默认预建可写共享数据包目录并注册/启动 PlayfastService（安装后即免手动点权限）
    if (is_process_elevated() && fs::is_regular_file(main_exe, ec)) {
        wchar_t prog_data[MAX_PATH * 2]{};
        const DWORD pd_len = GetEnvironmentVariableW(L"ProgramData", prog_data, static_cast<DWORD>(std::size(prog_data)));
        if (pd_len > 0 && pd_len < std::size(prog_data)) {
            const fs::path pkg_dir = fs::path(prog_data) / L"playfast" / L"packages";
            fs::create_directories(pkg_dir, ec);
            PSECURITY_DESCRIPTOR sd = nullptr;
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    L"D:(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)", SDDL_REVISION_1, &sd, nullptr)
                && sd != nullptr) {
                BOOL dacl_present = FALSE;
                BOOL dacl_defaulted = FALSE;
                PACL dacl = nullptr;
                if (GetSecurityDescriptorDacl(sd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present && dacl != nullptr) {
                    std::wstring pkg_w = pkg_dir.wstring();
                    SetNamedSecurityInfoW(pkg_w.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                          nullptr, nullptr, dacl, nullptr);
                }
                LocalFree(sd);
            }
        }

        std::wstring svc_cmd = quote_cli_arg(main_exe.wstring()) + L" service install --start";
        wchar_t local_app[MAX_PATH * 2]{};
        const DWORD la_len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, static_cast<DWORD>(std::size(local_app)));
        if (la_len > 0 && la_len < std::size(local_app)) {
            const fs::path seed_dir = fs::path(local_app) / L"playfast";
            if (fs::is_directory(seed_dir, ec)) {
                svc_cmd += L" --seed-dir " + quote_cli_arg(seed_dir.wstring());
            }
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(main_exe.c_str(), svc_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, norm_dir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            WaitForSingleObject(pi.hProcess, 25000);
            CloseHandle(pi.hProcess);
        }
    }
}

std::wstring normalize_rel_manifest_key(std::string_view utf8_rel)
{
    std::wstring w = utf8_to_wide(utf8_rel);
    for (wchar_t &c : w) {
        if (c == L'/') {
            c = L'\\';
        }
        c = static_cast<wchar_t>(std::towlower(c));
    }
    while (!w.empty() && w.front() == L'\\') {
        w.erase(w.begin());
    }
    return w;
}

std::vector<std::string> read_existing_manifest_entries(const fs::path &target_dir)
{
    std::vector<std::string> entries;
    std::error_code ec;
    const fs::path manifest_path = target_dir / kManifestFileName;
    if (!fs::is_regular_file(manifest_path, ec)) {
        return entries;
    }
    std::ifstream in(manifest_path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        if (is_safe_relative_path(line)) {
            entries.push_back(std::move(line));
        }
    }
    return entries;
}

void prune_obsolete_manifest_files(const fs::path &target_dir,
                                   const std::vector<std::string> &old_entries,
                                   const ArchiveIndex &new_index)
{
    if (old_entries.empty()) {
        return;
    }
    std::set<std::wstring> new_keys;
    for (const FileEntry &fe : new_index.files) {
        new_keys.insert(normalize_rel_manifest_key(fe.rel_path));
    }

    std::set<std::wstring> candidate_dirs;
    for (const std::string &old_rel : old_entries) {
        const std::wstring key = normalize_rel_manifest_key(old_rel);
        if (key.empty() || new_keys.count(key) != 0) {
            continue;
        }
        const fs::path rel_path(utf8_to_wide(old_rel));
        const fs::path full_path = target_dir / rel_path;
        const DWORD attrs = GetFileAttributesW(full_path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                SetFileAttributesW(full_path.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
            DeleteFileW(full_path.c_str());
        }
        fs::path parent = rel_path.parent_path();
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
}

void write_install_manifest_file(const fs::path &target_dir, const ArchiveIndex &index)
{
    const fs::path manifest_path = target_dir / kManifestFileName;
    std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return;
    }
    for (const FileEntry &fe : index.files) {
        out.write(fe.rel_path.data(), static_cast<std::streamsize>(fe.rel_path.size()));
        out.put('\n');
    }
}

bool installer_move_file_with_retry(const fs::path &src, const fs::path &dst)
{
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
    }
    for (int attempt = 0; attempt < 20; ++attempt) {
        const DWORD attrs = GetFileAttributesW(dst.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(dst.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION && err != ERROR_ACCESS_DENIED) {
            break;
        }
        Sleep(150);
    }
    return false;
}

bool installer_copy_file_restore(const fs::path &src, const fs::path &dst)
{
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
    }
    const DWORD attrs = GetFileAttributesW(dst.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
        SetFileAttributesW(dst.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    return CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE;
}

bool installer_file_exists_checked(const fs::path &p, bool &out_exists, DWORD &out_err)
{
    out_exists = false;
    out_err = ERROR_SUCCESS;
    SetLastError(ERROR_SUCCESS);
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        out_exists = true;
        return true;
    }
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
        return true;
    }
    out_err = err;
    return false;
}

bool installer_recover_interrupted_swap(const fs::path &target_dir, std::wstring &out_error)
{
    const fs::path backup_dir = target_dir / L".pf_backup";
    const fs::path journal_path = target_dir / L".pf_swap_journal";
    std::error_code ec;

    const bool has_journal = fs::is_regular_file(journal_path, ec);
    ec.clear();
    const bool has_backup_dir = fs::is_directory(backup_dir, ec);
    ec.clear();
    if (!has_journal && !has_backup_dir) {
        return true;
    }

    std::vector<fs::path> backed_up;
    std::vector<fs::path> placed_new;
    if (has_journal) {
        std::ifstream jin(journal_path, std::ios::binary);
        std::string line;
        while (std::getline(jin, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            if (line.size() >= 3 && line[1] == '\t') {
                const fs::path rel_p(utf8_to_wide(line.substr(2)));
                if (line[0] == 'B') {
                    backed_up.push_back(rel_p);
                } else if (line[0] == 'N') {
                    placed_new.push_back(rel_p);
                }
            }
        }
    }

    if (has_backup_dir) {
        for (const fs::directory_entry &de : fs::recursive_directory_iterator(backup_dir, ec)) {
            if (!de.is_regular_file(ec)) {
                continue;
            }
            const fs::path rel = fs::relative(de.path(), backup_dir, ec);
            if (!ec && !rel.empty()) {
                if (std::find(backed_up.begin(), backed_up.end(), rel) == backed_up.end()) {
                    backed_up.push_back(rel);
                }
            }
        }
        ec.clear();
    }

    for (auto it = placed_new.rbegin(); it != placed_new.rend(); ++it) {
        const fs::path dst_p = target_dir / *it;
        const DWORD attrs = GetFileAttributesW(dst_p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(dst_p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        DeleteFileW(dst_p.c_str());
    }

    bool all_restored = true;
    for (auto it = backed_up.rbegin(); it != backed_up.rend(); ++it) {
        const fs::path bak_p = backup_dir / *it;
        const fs::path dst_p = target_dir / *it;
        bool bak_exists = false;
        DWORD attr_err = ERROR_SUCCESS;
        if (!installer_file_exists_checked(bak_p, bak_exists, attr_err) || !bak_exists) {
            continue;
        }
        if (!installer_move_file_with_retry(bak_p, dst_p) && !installer_copy_file_restore(bak_p, dst_p)) {
            all_restored = false;
        }
    }

    if (!all_restored) {
        out_error = L"检测到上次未完成的安装备份无法自动恢复，已保留备份目录：" + backup_dir.wstring();
        return false;
    }

    fs::remove_all(backup_dir, ec);
    ec.clear();
    fs::remove(journal_path, ec);
    return true;
}

template <typename ProgressFn>
bool extract_embedded_archive(const std::wstring &exe_path,
                              const fs::path &target_dir,
                              const std::wstring &custom_watch_exe,
                              ProgressFn &&on_progress,
                              uint64_t &out_total_bytes,
                              std::wstring &out_error)
{
    out_total_bytes = 0;
    ArchiveTrailer trailer{};
    if (!probe_embedded_archive(exe_path, trailer)) {
        out_error = L"当前安装程序未包含打包数据，请运行打包构建后的安装包。";
        return false;
    }

    HANDLE self_file = CreateFileW(
        exe_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (self_file == INVALID_HANDLE_VALUE) {
        out_error = L"无法读取安装包文件本身。";
        return false;
    }

    struct HandleGuard {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~HandleGuard()
        {
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
            }
        }
    } self_guard{self_file};

    std::vector<uint8_t> stored_index(static_cast<size_t>(trailer.index_stored_size));
    if (!read_exact_at(self_file, trailer.index_offset, stored_index.data(), stored_index.size())) {
        out_error = L"安装包索引读取失败，文件可能已损坏。";
        return false;
    }

    std::vector<uint8_t> raw_index;
    const ChunkAlgo idx_algo = (trailer.flags & kTrailerFlagIndexLzms) != 0 ? ChunkAlgo::Lzms : ChunkAlgo::None;
    if (!decompress_chunk_data(
            idx_algo, stored_index.data(), stored_index.size(), static_cast<size_t>(trailer.index_raw_size), raw_index)) {
        out_error = L"安装包索引解压失败，文件可能已损坏。";
        return false;
    }
    if (crc32_compute(raw_index.data(), raw_index.size()) != trailer.index_crc32) {
        out_error = L"安装包索引校验失败（CRC32 不匹配）。";
        return false;
    }

    ArchiveIndex index{};
    if (!deserialize_archive_index(raw_index.data(), raw_index.size(), index)) {
        out_error = L"安装包文件表格式无效。";
        return false;
    }

    on_progress(1);
    stop_all_playfast_instances(target_dir, custom_watch_exe);

    const std::vector<std::string> old_manifest_entries = read_existing_manifest_entries(target_dir);

    std::error_code ec;
    fs::create_directories(target_dir, ec);
    if (ec) {
        out_error = L"无法创建目标安装目录，请检查磁盘空间与目录权限。";
        return false;
    }

    // 先解压并全量 CRC32 校验到同盘固定临时目录，再以带日志备份/回滚方式替换目标文件，避免中途失败或断电留下半套混用 DLL
    if (!installer_recover_interrupted_swap(target_dir, out_error)) {
        return false;
    }
    for (const fs::directory_entry &de : fs::directory_iterator(target_dir, ec)) {
        ec.clear();
        const std::wstring fname = de.path().filename().wstring();
        if (fname.rfind(L".pf_stage_", 0) == 0) {
            std::error_code rm_ec;
            fs::remove_all(de.path(), rm_ec);
        }
    }
    ec.clear();

    const fs::path stage_dir = target_dir / L".pf_stage";
    const fs::path backup_dir = target_dir / L".pf_backup";
    const fs::path journal_path = target_dir / L".pf_swap_journal";
    struct TempDirGuard {
        fs::path stage;
        fs::path backup;
        fs::path journal;
        bool keep_backup = false;
        ~TempDirGuard()
        {
            std::error_code clean_ec;
            if (!stage.empty()) fs::remove_all(stage, clean_ec);
            if (!keep_backup) {
                if (!backup.empty()) fs::remove_all(backup, clean_ec);
                if (!journal.empty()) fs::remove(journal, clean_ec);
            }
        }
    } temp_guard{stage_dir, backup_dir, journal_path, false};

    fs::remove_all(stage_dir, ec);
    fs::remove_all(backup_dir, ec);
    fs::remove(journal_path, ec);
    ec.clear();
    fs::create_directories(stage_dir, ec);
    if (ec) {
        out_error = L"无法创建临时解压目录，请检查磁盘空间与目录权限。";
        return false;
    }

    for (const FileEntry &fe : index.files) {
        if (fe.file_size == 0) {
            const fs::path dst = stage_dir / fs::path(utf8_to_wide(fe.rel_path));
            HANDLE hf = open_output_file_with_retry(dst);
            if (hf == INVALID_HANDLE_VALUE) {
                out_error = L"无法创建文件：" + dst.filename().wstring();
                return false;
            }
            CloseHandle(hf);
        }
    }

    size_t file_idx = 0;
    while (file_idx < index.files.size() && index.files[file_idx].file_size == 0) {
        ++file_idx;
    }

    HandleGuard cur_out_file{};
    uint64_t cur_file_written = 0;
    uint32_t cur_file_crc = 0;
    uint64_t total_written = 0;
    int last_reported_pct = 1;

    std::vector<uint8_t> comp_buf;
    std::vector<uint8_t> raw_chunk;

    for (size_t ci = 0; ci < index.chunks.size(); ++ci) {
        const ChunkEntry &ce = index.chunks[ci];
        comp_buf.resize(ce.stored_size);
        if (!read_exact_at(self_file, ce.file_offset, comp_buf.data(), comp_buf.size())) {
            out_error = L"读取压缩数据块失败，安装包可能不完整。";
            return false;
        }
        if (!decompress_chunk_data(ce.algo, comp_buf.data(), comp_buf.size(), ce.raw_size, raw_chunk)) {
            out_error = L"解压数据块失败，安装包可能已损坏。";
            return false;
        }
        if (crc32_compute(raw_chunk.data(), raw_chunk.size()) != ce.raw_crc32) {
            out_error = L"数据块完整性校验失败（CRC32 错误）。";
            return false;
        }

        size_t chunk_cursor = 0;
        while (chunk_cursor < raw_chunk.size()) {
            if (file_idx >= index.files.size()) {
                out_error = L"安装包流边界异常。";
                return false;
            }
            const FileEntry &fe = index.files[file_idx];
            if (cur_out_file.h == INVALID_HANDLE_VALUE) {
                const fs::path dst = stage_dir / fs::path(utf8_to_wide(fe.rel_path));
                cur_out_file.h = open_output_file_with_retry(dst);
                if (cur_out_file.h == INVALID_HANDLE_VALUE) {
                    out_error = L"写入文件失败（可能被其他程序占用）：" + dst.filename().wstring();
                    return false;
                }
                cur_file_written = 0;
                cur_file_crc = 0;
            }

            const uint64_t file_rem = fe.file_size - cur_file_written;
            const size_t chunk_rem = raw_chunk.size() - chunk_cursor;
            const size_t slice = static_cast<size_t>(std::min<uint64_t>({file_rem, chunk_rem, 256u * 1024u}));

            DWORD written_now = 0;
            if (!WriteFile(cur_out_file.h, raw_chunk.data() + chunk_cursor, static_cast<DWORD>(slice), &written_now, nullptr)
                || written_now != slice) {
                out_error = L"磁盘写入失败，请检查目标磁盘剩余空间。";
                return false;
            }

            cur_file_crc = crc32_update(cur_file_crc, raw_chunk.data() + chunk_cursor, slice);
            chunk_cursor += slice;
            cur_file_written += slice;
            total_written += slice;

            if (index.total_uncompressed_bytes > 0) {
                const int pct = std::clamp(
                    static_cast<int>((total_written * 94u) / index.total_uncompressed_bytes), 1, 94);
                if (pct > last_reported_pct) {
                    last_reported_pct = pct;
                    on_progress(pct);
                }
            }

            if (cur_file_written == fe.file_size) {
                CloseHandle(cur_out_file.h);
                cur_out_file.h = INVALID_HANDLE_VALUE;
                if (cur_file_crc != fe.file_crc32) {
                    out_error = L"解压后文件校验不一致：" + utf8_to_wide(fe.rel_path);
                    return false;
                }
                ++file_idx;
                while (file_idx < index.files.size() && index.files[file_idx].file_size == 0) {
                    ++file_idx;
                }
            }
        }
    }

    if (total_written != index.total_uncompressed_bytes) {
        out_error = L"解压字节数不完整。";
        return false;
    }

    // 全部解压并校验完成后，再逐文件记录 journal、备份旧版并移入新版；任一文件失败则全量回滚，恢复失败时保留备份
    std::ofstream journal_out(journal_path, std::ios::binary | std::ios::trunc);
    if (!journal_out) {
        out_error = L"无法创建替换日志文件，请检查目标目录权限与磁盘空间。";
        return false;
    }
    std::vector<fs::path> backed_up;
    std::vector<fs::path> placed_new;
    bool swap_failed = false;
    std::wstring swap_failed_file;
    for (const FileEntry &fe : index.files) {
        const fs::path rel_p(utf8_to_wide(fe.rel_path));
        const fs::path src_p = stage_dir / rel_p;
        const fs::path dst_p = target_dir / rel_p;
        const fs::path bak_p = backup_dir / rel_p;
        bool dst_exists = false;
        DWORD attr_err = ERROR_SUCCESS;
        if (!installer_file_exists_checked(dst_p, dst_exists, attr_err)) {
            swap_failed = true;
            swap_failed_file = rel_p.filename().wstring();
            break;
        }
        if (dst_exists) {
            journal_out << "B\t" << fe.rel_path << "\n";
            journal_out.flush();
            if (!installer_move_file_with_retry(dst_p, bak_p)) {
                swap_failed = true;
                swap_failed_file = rel_p.filename().wstring();
                break;
            }
            backed_up.push_back(rel_p);
        }
        journal_out << "N\t" << fe.rel_path << "\n";
        journal_out.flush();
        if (!installer_move_file_with_retry(src_p, dst_p)) {
            swap_failed = true;
            swap_failed_file = rel_p.filename().wstring();
            break;
        }
        placed_new.push_back(rel_p);
    }
    journal_out.close();

    if (swap_failed) {
        for (auto it = placed_new.rbegin(); it != placed_new.rend(); ++it) {
            const fs::path dst_p = target_dir / *it;
            const DWORD attrs = GetFileAttributesW(dst_p.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                SetFileAttributesW(dst_p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
            DeleteFileW(dst_p.c_str());
        }
        bool rollback_all_ok = true;
        for (auto it = backed_up.rbegin(); it != backed_up.rend(); ++it) {
            const fs::path bak_p = backup_dir / *it;
            const fs::path dst_p = target_dir / *it;
            if (!installer_move_file_with_retry(bak_p, dst_p) && !installer_copy_file_restore(bak_p, dst_p)) {
                rollback_all_ok = false;
            }
        }
        if (!rollback_all_ok) {
            temp_guard.keep_backup = true;
            out_error = L"替换文件失败且部分旧文件恢复失败（备份已保留在 " + backup_dir.wstring() + L"）："
                + swap_failed_file;
            return false;
        }
        out_error = L"替换文件失败（可能被其他程序占用，已自动回滚旧版）：" + swap_failed_file;
        return false;
    }

    prune_obsolete_manifest_files(target_dir, old_manifest_entries, index);
    write_install_manifest_file(target_dir, index);
    out_total_bytes = index.total_uncompressed_bytes;
    on_progress(99);
    return true;
}

struct InstallerCliOptions {
    std::wstring custom_dir;
    std::wstring watch_process_name;
    std::wstring cleanup_dir;
    DWORD wait_pid = 0;
    bool silent = false;
    bool no_shortcuts = false;
    bool no_registry = false;
    bool auto_install = false;
    bool close_running = false;
    bool verify_window = false;
    bool verify_elevation = false;
    bool update_mode = false;
    bool relaunch = false;
    bool no_ui = false;
};

enum class UiState {
    Ready,
    ConfirmCloseApp,
    Installing,
    Finished,
};

enum class HitPart {
    None,
    MinButton,
    CloseButton,
    PrimaryButton,
    BrowseButton,
    PathBox,
    DesktopCheckbox,
    ConfirmCloseYesButton,
    ConfirmCloseNoButton,
};

class InstallerWindow {
public:
    InstallerWindow(HINSTANCE hinst, std::wstring initial_dir, const InstallerCliOptions &opts)
        : hinst_(hinst)
        , dark_mode_(query_system_dark_mode())
        , palette_(make_palette(dark_mode_))
        , install_dir_(std::move(initial_dir))
        , watch_process_name_(opts.watch_process_name)
        , auto_start_(opts.auto_install)
        , close_running_confirmed_(opts.close_running)
        , no_registry_(opts.no_registry)
        , create_desktop_shortcut_(!opts.no_shortcuts)
        , exe_path_(current_executable_path())
    {
    }

    ~InstallerWindow()
    {
        if (worker_.joinable()) {
            worker_.join();
        }
        if (edit_brush_ != nullptr) {
            DeleteObject(edit_brush_);
        }
        if (edit_font_ != nullptr) {
            DeleteObject(edit_font_);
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
        wc.lpfnWndProc = &InstallerWindow::wnd_proc_entry_thunk;
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hinst_, MAKEINTRESOURCEW(kResIdAppIcon));
        wc.hIconSm = static_cast<HICON>(
            LoadImageW(hinst_, MAKEINTRESOURCEW(kResIdAppIcon), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.lpszClassName = L"PlayfastNativeInstallerWnd";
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
            L"playfast 安装程序",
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
        create_path_edit_control();

        if (nCmdShow != SW_HIDE) {
            ShowWindow(hwnd_, nCmdShow);
            UpdateWindow(hwnd_);
        }

        if (auto_start_) {
            start_installation();
        }
        return true;
    }

    int verify_window_geometry() const
    {
        if (hwnd_ == nullptr || edit_hwnd_ == nullptr) {
            return 1;
        }
        RECT win_rc{};
        RECT cli_rc{};
        RECT edit_rc{};
        GetWindowRect(hwnd_, &win_rc);
        GetClientRect(hwnd_, &cli_rc);
        GetWindowRect(edit_hwnd_, &edit_rc);
        MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<LPPOINT>(&edit_rc), 2);

        const int win_w = win_rc.right - win_rc.left;
        const int win_h = win_rc.bottom - win_rc.top;
        const int cli_w = cli_rc.right - cli_rc.left;
        const int cli_h = cli_rc.bottom - cli_rc.top;
        const int expected_w = dip_to_px(kWindowWidthDip);
        const int expected_h = dip_to_px(kWindowHeightDip);
        const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        const bool has_outer_caption = (style & WS_CAPTION) == WS_CAPTION;

        char report[256]{};
        const int n = std::snprintf(
            report,
            sizeof(report),
            "dpi=%.0f expected=%dx%d window=%dx%d client=%dx%d edit=(%ld,%ld..%ld,%ld) has_caption=%d\n",
            dpi_,
            expected_w,
            expected_h,
            win_w,
            win_h,
            cli_w,
            cli_h,
            edit_rc.left,
            edit_rc.top,
            edit_rc.right,
            edit_rc.bottom,
            has_outer_caption ? 1 : 0);
        HANDLE std_out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (n > 0 && std_out != nullptr && std_out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(std_out, report, static_cast<DWORD>(n), &written, nullptr);
        }

        DestroyWindow(hwnd_);
        if (has_outer_caption || cli_w != expected_w || cli_h != expected_h || win_w != expected_w || win_h != expected_h) {
            return 2;
        }
        if (edit_rc.bottom >= cli_h - dip_to_px(24.0f)) {
            return 3;
        }
        return 0;
    }

private:
    static LRESULT CALLBACK wnd_proc_entry_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        InstallerWindow *self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lp);
            self = static_cast<InstallerWindow *>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<InstallerWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self != nullptr) {
            return self->handle_message(msg, wp, lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK edit_subclass_proc(HWND hwnd,
                                               UINT msg,
                                               WPARAM wp,
                                               LPARAM lp,
                                               UINT_PTR uIdSubclass,
                                               DWORD_PTR dwRefData)
    {
        (void)uIdSubclass;
        auto *self = reinterpret_cast<InstallerWindow *>(dwRefData);
        if (self != nullptr) {
            if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
                self->edit_focused_ = (msg == WM_SETFOCUS);
                InvalidateRect(self->hwnd_, nullptr, FALSE);
            } else if (msg == WM_KEYDOWN && wp == VK_RETURN) {
                if (self->state_ == UiState::Ready) {
                    self->start_installation();
                    return 0;
                }
            }
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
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

    static D2D1_RECT_F min_button_rect() noexcept { return D2D1::RectF(408.0f, 0.0f, 454.0f, 36.0f); }
    static D2D1_RECT_F close_button_rect() noexcept { return D2D1::RectF(454.0f, 0.0f, 500.0f, 36.0f); }
    static D2D1_RECT_F primary_button_rect() noexcept { return D2D1::RectF(150.0f, 166.0f, 350.0f, 214.0f); }
    static D2D1_RECT_F path_box_rect() noexcept { return D2D1::RectF(36.0f, 270.0f, 386.0f, 308.0f); }
    static D2D1_RECT_F browse_button_rect() noexcept { return D2D1::RectF(394.0f, 270.0f, 464.0f, 308.0f); }
    static D2D1_RECT_F progress_bar_rect() noexcept { return D2D1::RectF(70.0f, 204.0f, 430.0f, 214.0f); }
    static D2D1_RECT_F desktop_checkbox_rect() noexcept { return D2D1::RectF(172.0f, 238.0f, 328.0f, 270.0f); }
    static D2D1_RECT_F confirm_card_rect() noexcept { return D2D1::RectF(70.0f, 83.0f, 430.0f, 257.0f); }
    static D2D1_RECT_F confirm_yes_button_rect() noexcept { return D2D1::RectF(130.0f, 193.0f, 242.0f, 233.0f); }
    static D2D1_RECT_F confirm_no_button_rect() noexcept { return D2D1::RectF(258.0f, 193.0f, 370.0f, 233.0f); }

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
                                  DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  14.0f,
                                  L"zh-CN",
                                  &fmt_dialog_btn_);
        if (fmt_dialog_btn_) {
            fmt_dialog_btn_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_dialog_btn_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        dwrite_->CreateTextFormat(L"Microsoft YaHei UI",
                                  nullptr,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL,
                                  13.0f,
                                  L"zh-CN",
                                  &fmt_dialog_body_);
        if (fmt_dialog_body_) {
            fmt_dialog_body_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt_dialog_body_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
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

    void update_edit_font_and_bounds()
    {
        if (edit_hwnd_ == nullptr) {
            return;
        }
        if (edit_font_ != nullptr) {
            DeleteObject(edit_font_);
            edit_font_ = nullptr;
        }
        const int font_px = -dip_to_px(13.0f);
        edit_font_ = CreateFontW(font_px,
                                 0,
                                 0,
                                 0,
                                 FW_NORMAL,
                                 FALSE,
                                 FALSE,
                                 FALSE,
                                 DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS,
                                 L"Microsoft YaHei UI");
        SendMessageW(edit_hwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);

        const D2D1_RECT_F box_dip = path_box_rect();
        const int box_left = dip_to_px(box_dip.left);
        const int box_top = dip_to_px(box_dip.top);
        const int box_right = dip_to_px(box_dip.right);
        const int box_bottom = dip_to_px(box_dip.bottom);
        const int box_h = std::max(16, box_bottom - box_top);

        int text_h = dip_to_px(19.0f);
        if (HDC hdc = GetDC(edit_hwnd_)) {
            HGDIOBJ old_font = SelectObject(hdc, edit_font_);
            TEXTMETRICW tm{};
            if (GetTextMetricsW(hdc, &tm) && tm.tmHeight > 0) {
                text_h = static_cast<int>(tm.tmHeight) + 2;
            }
            SelectObject(hdc, old_font);
            ReleaseDC(edit_hwnd_, hdc);
        }

        const int pad_x = dip_to_px(12.0f);
        const int left = box_left + pad_x;
        const int width = std::max(40, (box_right - box_left) - pad_x * 2);
        const int height = std::min(box_h - 4, text_h);
        const int top = box_top + (box_h - height) / 2;
        SetWindowPos(edit_hwnd_, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void create_path_edit_control()
    {
        if (edit_brush_ != nullptr) {
            DeleteObject(edit_brush_);
        }
        edit_brush_ = CreateSolidBrush(hex_colorref(palette_.input_bg));

        edit_hwnd_ = CreateWindowExW(
            0,
            L"EDIT",
            install_dir_.c_str(),
            WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
            0,
            0,
            10,
            10,
            hwnd_,
            nullptr,
            hinst_,
            nullptr);
        if (edit_hwnd_ != nullptr) {
            SendMessageW(edit_hwnd_, EM_SETLIMITTEXT, 1024, 0);
            SetWindowSubclass(edit_hwnd_, &InstallerWindow::edit_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(this));
            update_edit_font_and_bounds();
            const int len = GetWindowTextLengthW(edit_hwnd_);
            SendMessageW(edit_hwnd_, EM_SETSEL, len, len);
        }
    }

    std::wstring current_path_text() const
    {
        if (edit_hwnd_ == nullptr) {
            return trim_path_input(install_dir_);
        }
        const int len = GetWindowTextLengthW(edit_hwnd_);
        if (len <= 0) {
            return {};
        }
        std::wstring buf(static_cast<size_t>(len + 1), L'\0');
        GetWindowTextW(edit_hwnd_, buf.data(), len + 1);
        buf.resize(static_cast<size_t>(len));
        return trim_path_input(std::move(buf));
    }

    void set_path_text(const std::wstring &path)
    {
        install_dir_ = path;
        if (edit_hwnd_ != nullptr) {
            SetWindowTextW(edit_hwnd_, path.c_str());
            const int len = GetWindowTextLengthW(edit_hwnd_);
            SendMessageW(edit_hwnd_, EM_SETSEL, len, len);
        }
        error_msg_.clear();
        InvalidateRect(hwnd_, nullptr, FALSE);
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
        if (state_ != UiState::Installing && point_in_rect(pt, close_button_rect())) {
            return HitPart::CloseButton;
        }
        if (state_ == UiState::Ready) {
            if (point_in_rect(pt, primary_button_rect())) {
                return HitPart::PrimaryButton;
            }
            if (point_in_rect(pt, browse_button_rect())) {
                return HitPart::BrowseButton;
            }
            if (point_in_rect(pt, path_box_rect())) {
                return HitPart::PathBox;
            }
        } else if (state_ == UiState::ConfirmCloseApp) {
            if (point_in_rect(pt, confirm_yes_button_rect())) {
                return HitPart::ConfirmCloseYesButton;
            }
            if (point_in_rect(pt, confirm_no_button_rect())) {
                return HitPart::ConfirmCloseNoButton;
            }
        } else if (state_ == UiState::Finished) {
            if (point_in_rect(pt, primary_button_rect())) {
                return HitPart::PrimaryButton;
            }
            if (point_in_rect(pt, desktop_checkbox_rect())) {
                return HitPart::DesktopCheckbox;
            }
        }
        return HitPart::None;
    }

    void open_folder_picker()
    {
        ComPtr<IFileOpenDialog> dlg;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            return;
        }
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        dlg->SetTitle(L"选择 playfast 安装目录");

        const std::wstring cur = current_path_text();
        if (!cur.empty()) {
            fs::path cur_path(cur);
            std::error_code ec;
            while (!cur_path.empty() && !fs::is_directory(cur_path, ec)) {
                const fs::path parent = cur_path.parent_path();
                if (parent == cur_path) {
                    break;
                }
                cur_path = parent;
            }
            if (!cur_path.empty() && fs::is_directory(cur_path, ec)) {
                ComPtr<IShellItem> folder_item;
                if (SUCCEEDED(SHCreateItemFromParsingName(cur_path.c_str(), nullptr, IID_PPV_ARGS(&folder_item)))) {
                    dlg->SetFolder(folder_item.Get());
                }
            }
        }

        if (SUCCEEDED(dlg->Show(hwnd_))) {
            ComPtr<IShellItem> result;
            if (SUCCEEDED(dlg->GetResult(&result))) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz != nullptr) {
                    fs::path chosen(psz);
                    CoTaskMemFree(psz);
                    if (!ends_with_playfast_segment(chosen)) {
                        chosen /= L"playfast";
                    }
                    set_path_text(chosen.lexically_normal().wstring());
                }
            }
        }
    }

    bool relaunch_elevated_autoinstall(const std::wstring &target_dir, bool close_running)
    {
        std::wstring params;
        if (close_running) {
            params += L"--close-running ";
        }
        if (no_registry_) {
            params += L"--no-registry ";
        }
        if (!create_desktop_shortcut_) {
            params += L"--no-shortcuts ";
        }
        if (!watch_process_name_.empty()) {
            params += L"--watch-process-name " + quote_cli_arg(watch_process_name_) + L" ";
        }
        params += L"--autoinstall " + quote_cli_arg(target_dir);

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
        DestroyWindow(hwnd_);
        return true;
    }

    void restore_ready_state_with_error(std::wstring err)
    {
        close_running_confirmed_ = false;
        state_ = UiState::Ready;
        hover_part_ = HitPart::None;
        down_part_ = HitPart::None;
        error_msg_ = std::move(err);
        if (edit_hwnd_ != nullptr) {
            ShowWindow(edit_hwnd_, SW_SHOW);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void confirm_close_running_and_install()
    {
        if (state_ != UiState::ConfirmCloseApp) {
            return;
        }
        const fs::path target_path = fs::path(install_dir_).lexically_normal();
        close_user_accessible_playfast_processes(target_path, watch_process_name_);
        close_running_confirmed_ = true;
        proceed_with_installation(target_path);
    }

    void start_installation()
    {
        if (state_ != UiState::Ready) {
            return;
        }
        const std::wstring raw_dir = current_path_text();
        if (raw_dir.empty()) {
            error_msg_ = L"请选择有效的安装路径。";
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        const fs::path target_path = fs::path(raw_dir).lexically_normal();
        if (target_path.empty() || !target_path.is_absolute() || !target_path.has_root_name()) {
            error_msg_ = L"安装路径无效或磁盘不存在，请重新选择安装路径。";
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        if (!close_running_confirmed_) {
            const RunningPlayfastState running = inspect_running_playfast(target_path, watch_process_name_);
            if (running.any_running) {
                install_dir_ = target_path.wstring();
                error_msg_.clear();
                state_ = UiState::ConfirmCloseApp;
                hover_part_ = HitPart::None;
                down_part_ = HitPart::None;
                if (edit_hwnd_ != nullptr) {
                    ShowWindow(edit_hwnd_, SW_HIDE);
                }
                SetFocus(hwnd_);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
        }

        proceed_with_installation(target_path);
    }

    void proceed_with_installation(const fs::path &target_path)
    {
        ArchiveTrailer dummy_tr{};
        if (!probe_embedded_archive(exe_path_, dummy_tr)) {
            if (close_running_confirmed_) {
                stop_all_playfast_instances(target_path, watch_process_name_);
            }
            restore_ready_state_with_error(L"当前安装器未嵌入程序包数据，请运行打包生成的安装程序。");
            return;
        }

        const bool elevated = is_process_elevated();
        const auto fail_already_autostart = [this]() {
            auto_start_ = false;
            restore_ready_state_with_error(
                L"未能获取管理员高完整性权限，请从资源管理器右键安装包选择“以管理员身份运行”。");
        };

        const RunningPlayfastState still_running = inspect_running_playfast(target_path, watch_process_name_);
        if (!elevated && still_running.needs_elevation_to_stop) {
            if (auto_start_) {
                fail_already_autostart();
                return;
            }
            if (relaunch_elevated_autoinstall(target_path.wstring(), true)) {
                return;
            }
            restore_ready_state_with_error(L"关闭正在运行的 playfast 后台服务需要管理员权限，已取消授权。");
            return;
        }

        // 正式安装（非 --no-registry 沙盒测试）默认自动安装并启动 PlayfastService，需要管理员权限。
        // 在未提权/低完整性阶段只做路径与根盘符校验，待高完整性子进程再去创建和探测目标目录。
        const bool need_service_elevation = !no_registry_;
        if (!elevated && need_service_elevation) {
            std::error_code root_ec;
            if (!target_path.is_absolute() || !target_path.has_root_name()
                || !fs::is_directory(target_path.root_path(), root_ec)) {
                restore_ready_state_with_error(L"安装路径无效或磁盘不存在，请重新选择安装路径。");
                return;
            }
            if (auto_start_) {
                fail_already_autostart();
                return;
            }
            if (relaunch_elevated_autoinstall(target_path.wstring(), close_running_confirmed_)) {
                return;
            }
            restore_ready_state_with_error(L"安装并启用 PlayfastService 系统后台服务需要管理员权限，已取消授权。");
            return;
        }

        const WriteProbeResult probe = probe_directory_writable(target_path);
        if (probe == WriteProbeResult::InvalidPath) {
            restore_ready_state_with_error(L"安装路径无效或磁盘不存在，请重新选择安装路径。");
            return;
        }
        if (!elevated && probe == WriteProbeResult::AccessDenied) {
            if (auto_start_) {
                fail_already_autostart();
                return;
            }
            if (relaunch_elevated_autoinstall(target_path.wstring(), close_running_confirmed_)) {
                return;
            }
            restore_ready_state_with_error(L"安装到目标路径及启用系统后台服务需要管理员权限，已取消授权。");
            return;
        }
        if (probe == WriteProbeResult::AccessDenied) {
            restore_ready_state_with_error(L"目标目录拒绝写入，请更换其他安装路径。");
            return;
        }

        install_dir_ = target_path.wstring();
        error_msg_.clear();
        state_ = UiState::Installing;
        hover_part_ = HitPart::None;
        down_part_ = HitPart::None;
        displayed_progress_ = 0.0f;
        target_progress_ = 0;
        worker_finished_ = false;
        worker_succeeded_ = false;

        if (edit_hwnd_ != nullptr) {
            ShowWindow(edit_hwnd_, SW_HIDE);
        }
        SetFocus(hwnd_);
        SetTimer(hwnd_, kAnimTimerId, 16, nullptr);
        InvalidateRect(hwnd_, nullptr, FALSE);

        if (worker_.joinable()) {
            worker_.join();
        }
        const HWND notify_hwnd = hwnd_;
        const std::wstring self_exe = exe_path_;
        const std::wstring watch_proc = watch_process_name_;
        const bool skip_reg = no_registry_;
        worker_ = std::thread([this, notify_hwnd, self_exe, target_path, watch_proc, skip_reg] {
            std::wstring err;
            uint64_t installed_bytes = 0;
            const bool ok = extract_embedded_archive(
                self_exe,
                target_path,
                watch_proc,
                [notify_hwnd](int pct) {
                    PostMessageW(notify_hwnd, WM_APP_INSTALL_PROGRESS, static_cast<WPARAM>(pct), 0);
                },
                installed_bytes,
                err);
            if (ok) {
                if (!skip_reg) {
                    register_installation_and_control_panel(target_path, installed_bytes);
                    pf::win::ensure_playfast_firewall_rules((target_path / L"playfast.exe").wstring());
                }
                PostMessageW(notify_hwnd, WM_APP_INSTALL_PROGRESS, 100, 0);
            } else {
                const std::lock_guard<std::mutex> lock(err_mutex_);
                worker_error_ = std::move(err);
            }
            PostMessageW(notify_hwnd, WM_APP_INSTALL_DONE, ok ? 1 : 0, 0);
        });
    }

    void tick_progress_animation()
    {
        if (state_ != UiState::Installing) {
            KillTimer(hwnd_, kAnimTimerId);
            return;
        }

        const float goal = static_cast<float>(target_progress_);
        if (displayed_progress_ < goal) {
            const float diff = goal - displayed_progress_;
            const float step = std::clamp(diff * 0.22f, 1.4f, 4.5f);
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
                    error_msg_ = worker_error_.empty() ? L"安装失败，请检查目标目录后重试。" : worker_error_;
                }
                close_running_confirmed_ = false;
                state_ = UiState::Ready;
                if (edit_hwnd_ != nullptr) {
                    ShowWindow(edit_hwnd_, SW_SHOW);
                }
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

        if (state_ == UiState::Ready || state_ == UiState::ConfirmCloseApp) {
            draw_primary_button(L"安装");
            if (state_ == UiState::Ready && !error_msg_.empty() && fmt_small_) {
                brush_->SetColor(hex_color(palette_.error_text));
                rt_->DrawTextW(error_msg_.c_str(),
                               static_cast<UINT32>(error_msg_.size()),
                               fmt_small_.Get(),
                               D2D1::RectF(30.0f, 222.0f, 470.0f, 244.0f),
                               brush_.Get());
            }
            draw_path_selector(state_ == UiState::ConfirmCloseApp);
            if (state_ == UiState::ConfirmCloseApp) {
                draw_confirm_close_modal();
                draw_window_controls();
            }
        } else if (state_ == UiState::Installing) {
            draw_progress_view();
        } else if (state_ == UiState::Finished) {
            if (fmt_small_) {
                const std::wstring ok_tip = L"安装完成";
                brush_->SetColor(hex_color(palette_.success_text));
                rt_->DrawTextW(ok_tip.c_str(),
                               static_cast<UINT32>(ok_tip.size()),
                               fmt_small_.Get(),
                               D2D1::RectF(150.0f, 136.0f, 350.0f, 158.0f),
                               brush_.Get());
            }
            draw_primary_button(L"完成");
            draw_desktop_shortcut_checkbox();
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
        const bool cls_enabled = (state_ != UiState::Installing);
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

    void draw_primary_button(const wchar_t *label)
    {
        const D2D1_RECT_F rc = primary_button_rect();
        const D2D1_ROUNDED_RECT rrc = D2D1::RoundedRect(rc, 10.0f, 10.0f);

        uint32_t fill_hex = palette_.accent;
        if (down_part_ == HitPart::PrimaryButton) {
            fill_hex = palette_.accent_down;
        } else if (hover_part_ == HitPart::PrimaryButton) {
            fill_hex = palette_.accent_hover;
        }
        brush_->SetColor(hex_color(fill_hex));
        rt_->FillRoundedRectangle(rrc, brush_.Get());

        if (fmt_primary_btn_ && label != nullptr) {
            brush_->SetColor(D2D1::ColorF(D2D1::ColorF::White));
            rt_->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)), fmt_primary_btn_.Get(), rc, brush_.Get());
        }
    }

    void draw_path_selector(bool draw_static_path_text = false)
    {
        if (fmt_label_left_) {
            const wchar_t *caption = L"安装路径";
            brush_->SetColor(hex_color(palette_.text_muted));
            rt_->DrawTextW(caption,
                           static_cast<UINT32>(std::wcslen(caption)),
                           fmt_label_left_.Get(),
                           D2D1::RectF(38.0f, 246.0f, 200.0f, 266.0f),
                           brush_.Get());
        }

        const D2D1_RECT_F box_rc = path_box_rect();
        const D2D1_ROUNDED_RECT box_rrc = D2D1::RoundedRect(box_rc, 8.0f, 8.0f);
        brush_->SetColor(hex_color(palette_.input_bg));
        rt_->FillRoundedRectangle(box_rrc, brush_.Get());

        const bool show_focus = edit_focused_ && !draw_static_path_text;
        brush_->SetColor(hex_color(show_focus ? palette_.accent : palette_.input_border));
        rt_->DrawRoundedRectangle(box_rrc, brush_.Get(), show_focus ? 1.5f : 1.0f);

        if (draw_static_path_text && fmt_label_left_ && !install_dir_.empty()) {
            const D2D1_RECT_F clip_rc = D2D1::RectF(box_rc.left + 12.0f, box_rc.top, box_rc.right - 12.0f, box_rc.bottom);
            rt_->PushAxisAlignedClip(clip_rc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->DrawTextW(install_dir_.c_str(),
                           static_cast<UINT32>(install_dir_.size()),
                           fmt_label_left_.Get(),
                           D2D1::RectF(clip_rc.left, clip_rc.top, clip_rc.left + 1200.0f, clip_rc.bottom),
                           brush_.Get());
            rt_->PopAxisAlignedClip();
        }

        const D2D1_RECT_F brw_rc = browse_button_rect();
        const D2D1_ROUNDED_RECT brw_rrc = D2D1::RoundedRect(brw_rc, 8.0f, 8.0f);
        uint32_t brw_fill = palette_.sec_btn_bg;
        if (down_part_ == HitPart::BrowseButton) {
            brw_fill = palette_.sec_btn_down;
        } else if (hover_part_ == HitPart::BrowseButton) {
            brw_fill = palette_.sec_btn_hover;
        }
        brush_->SetColor(hex_color(brw_fill));
        rt_->FillRoundedRectangle(brw_rrc, brush_.Get());

        brush_->SetColor(hex_color(palette_.sec_btn_border));
        rt_->DrawRoundedRectangle(brw_rrc, brush_.Get(), 1.0f);

        if (fmt_small_) {
            const wchar_t *btn_text = L"浏览...";
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->DrawTextW(
                btn_text, static_cast<UINT32>(std::wcslen(btn_text)), fmt_small_.Get(), brw_rc, brush_.Get());
        }
    }

    void draw_confirm_close_modal()
    {
        // 半透明遮罩层
        brush_->SetColor(dark_mode_ ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.62f)
                                    : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.34f));
        rt_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, kWindowWidthDip, kWindowHeightDip), 8.0f, 8.0f),
            brush_.Get());

        // 居中圆角提示卡片
        const D2D1_RECT_F card_rc = confirm_card_rect();
        const D2D1_ROUNDED_RECT card_rrc = D2D1::RoundedRect(card_rc, 14.0f, 14.0f);
        brush_->SetColor(hex_color(dark_mode_ ? 0x1B1E27u : 0xFFFFFFu));
        rt_->FillRoundedRectangle(card_rrc, brush_.Get());
        brush_->SetColor(hex_color(dark_mode_ ? 0x323646u : 0xD5DBE6u));
        rt_->DrawRoundedRectangle(card_rrc, brush_.Get(), 1.0f);

        if (fmt_primary_btn_) {
            const wchar_t *title = L"检测到 playfast 正在运行";
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->DrawTextW(title,
                           static_cast<UINT32>(std::wcslen(title)),
                           fmt_primary_btn_.Get(),
                           D2D1::RectF(card_rc.left + 20.0f, card_rc.top + 24.0f, card_rc.right - 20.0f, card_rc.top + 50.0f),
                           brush_.Get());
        }

        if (fmt_dialog_body_) {
            const wchar_t *msg = L"是否关闭 playfast 并继续安装？";
            brush_->SetColor(hex_color(palette_.text_muted));
            rt_->DrawTextW(msg,
                           static_cast<UINT32>(std::wcslen(msg)),
                           fmt_dialog_body_.Get(),
                           D2D1::RectF(card_rc.left + 20.0f, card_rc.top + 58.0f, card_rc.right - 20.0f, card_rc.top + 84.0f),
                           brush_.Get());
        }

        // “是”按钮（主色调：关闭 playfast 并继续安装）
        const D2D1_RECT_F yes_rc = confirm_yes_button_rect();
        const D2D1_ROUNDED_RECT yes_rrc = D2D1::RoundedRect(yes_rc, 9.0f, 9.0f);
        uint32_t yes_fill = palette_.accent;
        if (down_part_ == HitPart::ConfirmCloseYesButton) {
            yes_fill = palette_.accent_down;
        } else if (hover_part_ == HitPart::ConfirmCloseYesButton) {
            yes_fill = palette_.accent_hover;
        }
        brush_->SetColor(hex_color(yes_fill));
        rt_->FillRoundedRectangle(yes_rrc, brush_.Get());
        if (fmt_dialog_btn_) {
            const wchar_t *yes_label = L"是";
            brush_->SetColor(D2D1::ColorF(D2D1::ColorF::White));
            rt_->DrawTextW(
                yes_label, static_cast<UINT32>(std::wcslen(yes_label)), fmt_dialog_btn_.Get(), yes_rc, brush_.Get());
        }

        // “否”按钮（次级样式：退出安装程序）
        const D2D1_RECT_F no_rc = confirm_no_button_rect();
        const D2D1_ROUNDED_RECT no_rrc = D2D1::RoundedRect(no_rc, 9.0f, 9.0f);
        uint32_t no_fill = palette_.sec_btn_bg;
        if (down_part_ == HitPart::ConfirmCloseNoButton) {
            no_fill = palette_.sec_btn_down;
        } else if (hover_part_ == HitPart::ConfirmCloseNoButton) {
            no_fill = palette_.sec_btn_hover;
        }
        brush_->SetColor(hex_color(no_fill));
        rt_->FillRoundedRectangle(no_rrc, brush_.Get());
        brush_->SetColor(hex_color(palette_.sec_btn_border));
        rt_->DrawRoundedRectangle(no_rrc, brush_.Get(), 1.0f);
        if (fmt_dialog_btn_) {
            const wchar_t *no_label = L"否";
            brush_->SetColor(hex_color(palette_.text_primary));
            rt_->DrawTextW(
                no_label, static_cast<UINT32>(std::wcslen(no_label)), fmt_dialog_btn_.Get(), no_rc, brush_.Get());
        }
    }

    void draw_desktop_shortcut_checkbox()
    {
        const wchar_t *label = L"添加桌面快捷方式";
        const UINT32 label_len = static_cast<UINT32>(std::wcslen(label));

        constexpr float box_size = 18.0f;
        constexpr float gap = 8.0f;
        float text_w = 104.0f;

        ComPtr<IDWriteTextLayout> layout;
        if (dwrite_ && fmt_label_left_
            && SUCCEEDED(dwrite_->CreateTextLayout(label, label_len, fmt_label_left_.Get(), 260.0f, 24.0f, &layout))) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm)) && tm.width > 0.0f) {
                text_w = std::ceil(tm.width);
            }
        }

        const float total_w = box_size + gap + text_w;
        const float start_x = (kWindowWidthDip - total_w) * 0.5f;
        const float center_y = 254.0f;
        const D2D1_RECT_F box_rc = D2D1::RectF(
            start_x, center_y - box_size * 0.5f, start_x + box_size, center_y + box_size * 0.5f);
        const D2D1_ROUNDED_RECT box_rrc = D2D1::RoundedRect(box_rc, 4.5f, 4.5f);

        const bool hovered = (hover_part_ == HitPart::DesktopCheckbox);
        const bool pressed = (down_part_ == HitPart::DesktopCheckbox);

        if (create_desktop_shortcut_) {
            uint32_t fill_hex = palette_.accent;
            if (pressed) {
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
                        brush_->SetColor(D2D1::ColorF(D2D1::ColorF::White));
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
            brush_->SetColor(hex_color(palette_.text_primary));
            const D2D1_RECT_F text_rc = D2D1::RectF(
                box_rc.right + gap, center_y - 12.0f, box_rc.right + gap + text_w + 6.0f, center_y + 12.0f);
            rt_->DrawTextW(label, label_len, fmt_label_left_.Get(), text_rc, brush_.Get());
        }
    }

    void finish_and_close()
    {
        if (state_ == UiState::Finished && !finish_committed_) {
            finish_committed_ = true;
            if (create_desktop_shortcut_ && !install_dir_.empty()) {
                create_desktop_shortcut(fs::path(install_dir_));
            }
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        }
        DestroyWindow(hwnd_);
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
            const wchar_t *status_str = L"正在安装，请稍候...";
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
            update_edit_font_and_bounds();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_CTLCOLOREDIT: {
            const auto hdc = reinterpret_cast<HDC>(wp);
            const auto child = reinterpret_cast<HWND>(lp);
            if (child == edit_hwnd_ && edit_brush_ != nullptr) {
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, hex_colorref(palette_.input_bg));
                SetTextColor(hdc, hex_colorref(palette_.text_primary));
                return reinterpret_cast<LRESULT>(edit_brush_);
            }
            break;
        }

        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                const bool hand = (hover_part_ == HitPart::PrimaryButton
                                   || hover_part_ == HitPart::BrowseButton
                                   || hover_part_ == HitPart::DesktopCheckbox
                                   || hover_part_ == HitPart::ConfirmCloseYesButton
                                   || hover_part_ == HitPart::ConfirmCloseNoButton);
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
            if (part == HitPart::PathBox) {
                if (edit_hwnd_ != nullptr && state_ == UiState::Ready) {
                    SetFocus(edit_hwnd_);
                }
                return 0;
            }
            if (edit_hwnd_ != nullptr && GetFocus() == edit_hwnd_) {
                SetFocus(hwnd_);
            }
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
                    if (state_ != UiState::Installing) {
                        finish_and_close();
                    }
                } else if (pressed == HitPart::BrowseButton) {
                    if (state_ == UiState::Ready) {
                        open_folder_picker();
                    }
                } else if (pressed == HitPart::DesktopCheckbox) {
                    if (state_ == UiState::Finished) {
                        create_desktop_shortcut_ = !create_desktop_shortcut_;
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    }
                } else if (pressed == HitPart::PrimaryButton) {
                    if (state_ == UiState::Ready) {
                        start_installation();
                    } else if (state_ == UiState::Finished) {
                        finish_and_close();
                    }
                } else if (pressed == HitPart::ConfirmCloseYesButton) {
                    if (state_ == UiState::ConfirmCloseApp) {
                        confirm_close_running_and_install();
                    }
                } else if (pressed == HitPart::ConfirmCloseNoButton) {
                    if (state_ == UiState::ConfirmCloseApp) {
                        DestroyWindow(hwnd_);
                    }
                }
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (state_ == UiState::ConfirmCloseApp) {
                if (wp == VK_RETURN || wp == 'Y') {
                    confirm_close_running_and_install();
                    return 0;
                }
                if (wp == VK_ESCAPE || wp == 'N') {
                    DestroyWindow(hwnd_);
                    return 0;
                }
                break;
            }
            if (wp == VK_RETURN) {
                if (state_ == UiState::Ready) {
                    start_installation();
                    return 0;
                }
                if (state_ == UiState::Finished) {
                    finish_and_close();
                    return 0;
                }
            } else if (wp == VK_SPACE && state_ == UiState::Finished) {
                create_desktop_shortcut_ = !create_desktop_shortcut_;
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            } else if (wp == VK_ESCAPE && state_ == UiState::Finished) {
                finish_and_close();
                return 0;
            }
            break;

        case WM_TIMER:
            if (wp == kAnimTimerId) {
                tick_progress_animation();
                return 0;
            }
            break;

        case WM_APP_INSTALL_PROGRESS: {
            const int pct = std::clamp(static_cast<int>(wp), 0, 100);
            if (pct > target_progress_) {
                target_progress_ = pct;
            }
            return 0;
        }

        case WM_APP_INSTALL_DONE:
            worker_succeeded_ = (wp != 0);
            worker_finished_ = true;
            if (worker_succeeded_) {
                target_progress_ = 100;
            }
            tick_progress_animation();
            return 0;

        case WM_CLOSE:
            if (state_ == UiState::Installing) {
                return 0;
            }
            finish_and_close();
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd_, kAnimTimerId);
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
    HWND edit_hwnd_ = nullptr;
    HFONT edit_font_ = nullptr;
    HBRUSH edit_brush_ = nullptr;
    float dpi_ = 96.0f;

    bool dark_mode_ = true;
    ThemePalette palette_{};
    UiState state_ = UiState::Ready;
    HitPart hover_part_ = HitPart::None;
    HitPart down_part_ = HitPart::None;
    bool tracking_mouse_ = false;
    bool edit_focused_ = false;

    std::wstring install_dir_;
    std::wstring watch_process_name_;
    bool auto_start_ = false;
    bool close_running_confirmed_ = false;
    bool no_registry_ = false;
    bool create_desktop_shortcut_ = true;
    bool finish_committed_ = false;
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
    ComPtr<IDWriteTextFormat> fmt_dialog_btn_;
    ComPtr<IDWriteTextFormat> fmt_dialog_body_;
    ComPtr<IDWriteTextFormat> fmt_small_;
    ComPtr<IDWriteTextFormat> fmt_label_left_;
    ComPtr<IDWriteTextFormat> fmt_percent_;
    ComPtr<IWICImagingFactory> wic_;
};

void wait_for_pid_exit(DWORD pid, DWORD timeout_ms)
{
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return;
    }
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (h != nullptr) {
        WaitForSingleObject(h, timeout_ms);
        CloseHandle(h);
    }
}

void enable_impersonate_privilege_for_current_token()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        return;
    }
    LUID luid{};
    if (LookupPrivilegeValueW(nullptr, SE_IMPERSONATE_NAME, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    }
    CloseHandle(tok);
}

void launch_app_as_desktop_user(const fs::path &exe_path, const std::wstring &extra_args, const fs::path &work_dir)
{
    std::error_code ec;
    if (!fs::is_regular_file(exe_path, ec)) {
        return;
    }
    std::wstring cmd = quote_cli_arg(exe_path.wstring());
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
            HANDLE shell_proc = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, shell_pid);
            if (shell_proc != nullptr) {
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
                        enable_impersonate_privilege_for_current_token();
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

void schedule_directory_cleanup_after_exit(const fs::path &cleanup_dir, const fs::path &protected_target_dir)
{
    if (cleanup_dir.empty()) {
        return;
    }
    const fs::path norm_clean = cleanup_dir.lexically_normal();
    if (!norm_clean.is_absolute() || !norm_clean.has_parent_path() || norm_clean == norm_clean.root_path()) {
        return;
    }
    const std::wstring clean_key = normalize_lower_file_path(norm_clean);
    const std::wstring target_key = normalize_lower_file_path(protected_target_dir);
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
    cmd += quote_cli_arg(norm_clean.wstring());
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

void start_playfast_service_best_effort()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return;
    }
    SC_HANDLE svc = OpenServiceW(scm, kWindowsServiceName, SERVICE_START);
    if (svc != nullptr) {
        StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

int run_silent_install(const InstallerCliOptions &opts)
{
    wchar_t temp_dir[MAX_PATH + 1]{};
    if (!opts.cleanup_dir.empty() && GetTempPathW(MAX_PATH, temp_dir) > 0) {
        SetCurrentDirectoryW(temp_dir);
    }
    if (opts.wait_pid != 0) {
        wait_for_pid_exit(opts.wait_pid, 10000);
    }

    const fs::path dst =
        fs::path(opts.custom_dir.empty() ? resolve_default_install_dir() : opts.custom_dir).lexically_normal();
    const bool service_was_running = opts.update_mode && is_playfast_service_running();
    std::wstring err;
    uint64_t total_bytes = 0;
    if (!extract_embedded_archive(current_executable_path(), dst, opts.watch_process_name, [](int) {}, total_bytes, err)) {
        std::error_code ec;
        const bool existing_exe = fs::is_regular_file(dst / L"playfast.exe", ec);
        if (opts.update_mode) {
            if (existing_exe && service_was_running && is_process_elevated()) {
                start_playfast_service_best_effort();
            }
            if (opts.relaunch) {
                if (existing_exe) {
                    std::wstring relaunch_args;
                    if (!opts.cleanup_dir.empty()) {
                        relaunch_args = L"--cleanup-update-dir " + quote_cli_arg(opts.cleanup_dir)
                            + L" --cleanup-wait-pid " + std::to_wstring(GetCurrentProcessId());
                    }
                    launch_app_as_desktop_user(dst / L"playfast.exe", relaunch_args, dst);
                }
                if (!opts.no_ui) {
                    const std::wstring reason = err.empty()
                        ? L"无法完成文件替换，请确认目标目录未被占用且磁盘空间充足。"
                        : err;
                    const std::wstring msg = L"Playfast 自动更新失败：" + reason
                        + (existing_exe
                               ? L"\n\n已尝试重新启动原版 Playfast；请稍后重试或手动下载安装包覆盖安装。"
                               : L"\n\n请稍后重试或手动下载安装包覆盖安装。");
                    MessageBoxW(nullptr, msg.c_str(), L"Playfast 更新失败", MB_OK | MB_ICONERROR | MB_TOPMOST);
                }
            }
        }
        if (!opts.cleanup_dir.empty()) {
            schedule_directory_cleanup_after_exit(fs::path(opts.cleanup_dir), dst);
        }
        return 2;
    }
    if (!opts.no_registry) {
        register_installation_and_control_panel(dst, total_bytes);
        pf::win::ensure_playfast_firewall_rules((dst / L"playfast.exe").wstring());
    }
    if (!opts.no_shortcuts) {
        create_desktop_shortcut(dst, opts.update_mode);
    }
    if (opts.relaunch) {
        std::wstring relaunch_args;
        if (!opts.cleanup_dir.empty()) {
            relaunch_args = L"--cleanup-update-dir " + quote_cli_arg(opts.cleanup_dir)
                + L" --cleanup-wait-pid " + std::to_wstring(GetCurrentProcessId());
        }
        launch_app_as_desktop_user(dst / L"playfast.exe", relaunch_args, dst);
    }
    if (!opts.cleanup_dir.empty()) {
        schedule_directory_cleanup_after_exit(fs::path(opts.cleanup_dir), dst);
    }
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    int argc = 0;
    InstallerCliOptions opts{};

    if (LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--silent" || arg == L"/S") {
                opts.silent = true;
            } else if (arg == L"--no-shortcuts") {
                opts.no_shortcuts = true;
            } else if (arg == L"--no-registry") {
                opts.no_registry = true;
            } else if (arg == L"--close-running") {
                opts.close_running = true;
            } else if (arg == L"--verify-window") {
                opts.verify_window = true;
            } else if (arg == L"--verify-elevation") {
                opts.verify_elevation = true;
            } else if (arg == L"--update") {
                opts.update_mode = true;
            } else if (arg == L"--relaunch") {
                opts.relaunch = true;
            } else if (arg == L"--no-ui") {
                opts.no_ui = true;
            } else if (arg == L"--dir" && i + 1 < argc) {
                opts.custom_dir = trim_path_input(argv[++i]);
            } else if (arg == L"--cleanup-dir" && i + 1 < argc) {
                opts.cleanup_dir = trim_path_input(argv[++i]);
            } else if (arg == L"--wait-pid" && i + 1 < argc) {
                opts.wait_pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
            } else if (arg == L"--autoinstall" && i + 1 < argc) {
                opts.auto_install = true;
                opts.custom_dir = trim_path_input(argv[++i]);
            } else if (arg == L"--watch-process-name" && i + 1 < argc) {
                opts.watch_process_name = trim_path_input(argv[++i]);
            }
        }
        LocalFree(argv);
    }

    int exit_code = 0;
    if (opts.silent) {
        exit_code = run_silent_install(opts);
    } else if (opts.verify_elevation) {
        const bool elev = is_process_elevated();
        const char *msg = elev ? "elevated=1\n" : "elevated=0\n";
        HANDLE std_out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (std_out != nullptr && std_out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(std_out, msg, static_cast<DWORD>(std::strlen(msg)), &written, nullptr);
        }
        exit_code = elev ? 0 : 10;
    } else if (opts.verify_window) {
        const std::wstring init_dir = opts.custom_dir.empty() ? resolve_default_install_dir() : opts.custom_dir;
        InstallerCliOptions verify_opts = opts;
        verify_opts.auto_install = false;
        InstallerWindow app(hInstance, init_dir, verify_opts);
        if (!app.init_and_show(SW_HIDE)) {
            exit_code = 1;
        } else {
            exit_code = app.verify_window_geometry();
        }
    } else {
        const std::wstring init_dir = opts.custom_dir.empty() ? resolve_default_install_dir() : opts.custom_dir;
        InstallerWindow app(hInstance, init_dir, opts);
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
