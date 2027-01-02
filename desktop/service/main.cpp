// playfast service：Windows 系统服务（NT AUTHORITY\SYSTEM）角色模块。
//
// 子命令：
//   playfast service install [--data-dir <dir>] [--start]   注册（或更新）PlayfastService 并配置崩溃自恢复（需管理员）
//   playfast service uninstall                              停止并卸载 PlayfastService（需管理员）
//   playfast service start                                  启动 PlayfastService（需管理员）
//   playfast service stop                                   停止 PlayfastService（需管理员）
//   playfast service status                                 查询服务安装/运行与 Named Pipe 实时状态（普通用户可用）
//   playfast service --run [--data-dir <dir>]               由 SCM 在 Session 0 拉起的主守护进程
//   playfast service --worker [--data-dir <dir>]            由 Session 0 跨会话以 SYSTEM 令牌拉起的交互桌面 Worker
//                             [--pipe <pipe_name>] [--stop-event <name>] [--parent-pid <pid>] [--no-follow-desktop]
//
// 架构（Windows Session 0 隔离穿透）：
//   Session 0 (SCM -> playfast service --run, SYSTEM)
//     └── 监听 WTSGetActiveConsoleSessionId / SERVICE_CONTROL_SESSIONCHANGE
//     └── DuplicateTokenEx(SYSTEM) + SetTokenInformation(TokenSessionId) + CreateProcessAsUserW
//           └── 交互会话 (Session N -> playfast service --worker, NT AUTHORITY\SYSTEM)
//                 ├── 运行 pf_host（开启 follow_input_desktop，跟随 Winlogon 锁屏/登录/UAC 并突破 UIPI）
//                 └── 开放本地 Named Pipe (\\.\pipe\playfast_service_v1, PIPE_REJECT_REMOTE_CLIENTS) 供桌面 UI 控制

#include "service_config.h"
#include "service_ipc.h"
#include "../../core/src/win/firewall_util.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(PF_SERVICE_BUILDING)
#  define PF_SERVICE_API __declspec(dllexport)
#else
#  define PF_SERVICE_API __declspec(dllimport)
#endif

namespace {

using namespace pf::svc;

std::wstring utf8_to_wide(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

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

std::wstring current_executable_path()
{
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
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
    if (code == ERROR_ACCESS_DENIED) {
        return "Access denied (Administrator privileges required)";
    }
    return text.empty() ? ("Win32 error " + std::to_string(code)) : (text + " (err=" + std::to_string(code) + ")");
}

class FileLogger {
public:
    void init(const std::string &data_dir, const char *filename)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::string ignore;
        ensure_directory(data_dir, ignore);
        const std::string dir = data_dir.empty() ? default_service_data_dir() : data_dir;
        path_ = std::filesystem::path(utf8_to_wide(dir)) / utf8_to_wide(filename);
    }

    void write(const char *level, const std::string &msg)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (path_.empty()) {
            return;
        }
        std::error_code ec;
        if (std::filesystem::exists(path_, ec) && std::filesystem::file_size(path_, ec) > 2 * 1024 * 1024) {
            const std::filesystem::path backup = path_.wstring() + L".1";
            std::filesystem::rename(path_, backup, ec);
        }
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char stamp[64];
        std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear, st.wMonth, st.wDay,
                      st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        std::ofstream out(path_, std::ios::out | std::ios::app | std::ios::binary);
        if (out.is_open()) {
            out << "[" << stamp << "] [" << level << "] " << msg << "\n";
        }
    }

private:
    std::mutex mutex_;
    std::filesystem::path path_;
};

FileLogger g_logger;

void print_usage()
{
    std::fprintf(stderr,
                 "usage:\n"
                 "  playfast service install [--data-dir <dir>] [--seed-dir <dir>] [--start]\n"
                 "  playfast service uninstall\n"
                 "  playfast service start\n"
                 "  playfast service stop\n"
                 "  playfast service status\n"
                 "  playfast service --run [--data-dir <dir>]\n"
                 "  playfast service --worker [--data-dir <dir>] [--pipe <name>] [--stop-event <name>]\n"
                 "                            [--parent-pid <pid>] [--no-follow-desktop]\n");
}

void restrict_path_to_system_and_admins(const std::filesystem::path &path)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sd, nullptr)) {
        return;
    }
    BOOL dacl_present = FALSE;
    PACL dacl = nullptr;
    BOOL dacl_defaulted = FALSE;
    if (GetSecurityDescriptorDacl(sd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present && dacl != nullptr) {
        std::wstring target = path.wstring();
        SetNamedSecurityInfoW(target.data(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl,
                              nullptr);
    }
    LocalFree(sd);
}

void seed_identity_files_if_missing(const std::string &data_dir, const std::string &seed_dir)
{
    if (seed_dir.empty()) {
        return;
    }
    const std::string effective_data = data_dir.empty() ? default_service_data_dir() : data_dir;
    const std::filesystem::path src_dir(utf8_to_wide(seed_dir));
    const std::filesystem::path dst_dir(utf8_to_wide(effective_data));

    std::error_code ec;
    if (!std::filesystem::exists(src_dir, ec) || !std::filesystem::exists(dst_dir, ec)) {
        return;
    }
    if (std::filesystem::equivalent(src_dir, dst_dir, ec)) {
        return;
    }

    const auto src_conf = src_dir / L"identity.conf";
    const auto dst_conf = dst_dir / L"identity.conf";
    if (!std::filesystem::exists(dst_conf, ec) && std::filesystem::is_regular_file(src_conf, ec)) {
        if (std::filesystem::copy_file(src_conf, dst_conf, std::filesystem::copy_options::none, ec)) {
            restrict_path_to_system_and_admins(dst_conf);
        }
    }

    const auto src_cert = src_dir / L"host_cert.pem";
    const auto src_key = src_dir / L"host_key.pem";
    const auto dst_cert = dst_dir / L"host_cert.pem";
    const auto dst_key = dst_dir / L"host_key.pem";
    if ((!std::filesystem::exists(dst_cert, ec) || !std::filesystem::exists(dst_key, ec))
        && std::filesystem::is_regular_file(src_cert, ec) && std::filesystem::is_regular_file(src_key, ec)) {
        std::filesystem::copy_file(src_cert, dst_cert, std::filesystem::copy_options::overwrite_existing, ec);
        if (std::filesystem::copy_file(src_key, dst_key, std::filesystem::copy_options::overwrite_existing, ec)) {
            restrict_path_to_system_and_admins(dst_key);
        }
    }
}

// ---------------------------------------------------------------------------
// SCM 控制子命令：install / uninstall / start / stop / status
// ---------------------------------------------------------------------------

int cmd_start()
{
    const SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        std::fprintf(stderr, "playfast service start: OpenSCManager failed: %s\n",
                     format_win32_error(GetLastError()).c_str());
        return 1;
    }
    const SC_HANDLE svc = OpenServiceW(scm, kServiceNameW, SERVICE_START | SERVICE_QUERY_STATUS);
    if (svc == nullptr) {
        const DWORD err = GetLastError();
        CloseServiceHandle(scm);
        std::fprintf(stderr, "playfast service start: OpenService failed: %s\n", format_win32_error(err).c_str());
        return 1;
    }

    if (StartServiceW(svc, 0, nullptr) == FALSE) {
        const DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            std::fprintf(stderr, "playfast service start: StartService failed: %s\n", format_win32_error(err).c_str());
            return 1;
        }
    }

    // 等待服务进入 RUNNING（上限 15 秒）
    const ULONGLONG deadline = GetTickCount64() + 15000;
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    bool running = false;
    while (GetTickCount64() < deadline) {
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
            == FALSE) {
            break;
        }
        if (ssp.dwCurrentState == SERVICE_RUNNING) {
            running = true;
            break;
        }
        if (ssp.dwCurrentState == SERVICE_STOPPED) {
            break;
        }
        Sleep(150);
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!running) {
        std::fprintf(stderr, "playfast service start: service did not reach RUNNING state\n");
        return 1;
    }
    std::fprintf(stdout, "PlayfastService is running.\n");
    return 0;
}

int cmd_stop()
{
    const SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        std::fprintf(stderr, "playfast service stop: OpenSCManager failed: %s\n",
                     format_win32_error(GetLastError()).c_str());
        return 1;
    }
    const SC_HANDLE svc = OpenServiceW(scm, kServiceNameW, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc == nullptr) {
        const DWORD err = GetLastError();
        CloseServiceHandle(scm);
        std::fprintf(stderr, "playfast service stop: OpenService failed: %s\n", format_win32_error(err).c_str());
        return 1;
    }

    SERVICE_STATUS ss{};
    if (ControlService(svc, SERVICE_CONTROL_STOP, &ss) == FALSE) {
        const DWORD err = GetLastError();
        if (err != ERROR_SERVICE_NOT_ACTIVE) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            std::fprintf(stderr, "playfast service stop: ControlService failed: %s\n", format_win32_error(err).c_str());
            return 1;
        }
    }

    const ULONGLONG deadline = GetTickCount64() + 15000;
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    bool stopped = false;
    while (GetTickCount64() < deadline) {
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
            == FALSE) {
            break;
        }
        if (ssp.dwCurrentState == SERVICE_STOPPED) {
            stopped = true;
            break;
        }
        Sleep(150);
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!stopped) {
        std::fprintf(stderr, "playfast service stop: service did not stop within timeout\n");
        return 1;
    }
    std::fprintf(stdout, "PlayfastService stopped.\n");
    return 0;
}

int cmd_install(const std::string &data_dir, const std::string &seed_dir, bool start_after)
{
    const std::wstring exe = current_executable_path();
    if (exe.empty()) {
        std::fprintf(stderr, "playfast service install: cannot resolve executable path\n");
        return 1;
    }

    std::string dir_err;
    if (!ensure_directory(data_dir, dir_err)) {
        std::fprintf(stderr, "playfast service install: %s\n", dir_err.c_str());
        return 1;
    }
    seed_identity_files_if_missing(data_dir, seed_dir);

    std::wstring bin_path = L"\"" + exe + L"\" service --run";
    if (!data_dir.empty()) {
        bin_path += L" --data-dir \"" + utf8_to_wide(data_dir) + L"\"";
    }

    const SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (scm == nullptr) {
        std::fprintf(stderr, "playfast service install: OpenSCManager failed: %s\n",
                     format_win32_error(GetLastError()).c_str());
        return 1;
    }

    bool existed = false;
    SC_HANDLE svc = CreateServiceW(scm, kServiceNameW, kServiceDisplayNameW, SERVICE_ALL_ACCESS,
                                   SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                   bin_path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (svc == nullptr) {
        const DWORD err = GetLastError();
        if (err == ERROR_SERVICE_EXISTS) {
            existed = true;
            svc = OpenServiceW(scm, kServiceNameW, SERVICE_ALL_ACCESS);
            if (svc != nullptr) {
                if (ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                         bin_path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr,
                                         kServiceDisplayNameW)
                    == FALSE) {
                    const DWORD cfg_err = GetLastError();
                    CloseServiceHandle(svc);
                    CloseServiceHandle(scm);
                    std::fprintf(stderr, "playfast service install: ChangeServiceConfig failed: %s\n",
                                 format_win32_error(cfg_err).c_str());
                    return 1;
                }
            }
        }
        if (svc == nullptr) {
            CloseServiceHandle(scm);
            std::fprintf(stderr, "playfast service install: CreateService failed: %s\n",
                         format_win32_error(err).c_str());
            return 1;
        }
    }

    // 配置服务描述和崩溃自动重启策略。
    wchar_t desc_text[] = L"Playfast low-latency hardware-accelerated remote desktop background service "
                          L"(enables unattended access, lock screen / UAC control).";
    SERVICE_DESCRIPTIONW desc{};
    desc.lpDescription = desc_text;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    SC_ACTION actions[3]{};
    actions[0].Type = SC_ACTION_RESTART;
    actions[0].Delay = 3000;
    actions[1].Type = SC_ACTION_RESTART;
    actions[1].Delay = 5000;
    actions[2].Type = SC_ACTION_RESTART;
    actions[2].Delay = 10000;
    SERVICE_FAILURE_ACTIONSW failure{};
    failure.dwResetPeriod = 86400;
    failure.cActions = 3;
    failure.lpsaActions = actions;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    (void)pf::win::ensure_playfast_firewall_rules(exe);
    std::fprintf(stdout, "PlayfastService installed successfully.\n");
    if (start_after) {
        if (existed) {
            // 若已有旧版/旧路径服务正在运行，先停服再以最新二进制路径拉起。
            (void)cmd_stop();
        }
        return cmd_start();
    }
    return 0;
}

int cmd_uninstall()
{
    const SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        std::fprintf(stderr, "playfast service uninstall: OpenSCManager failed: %s\n",
                     format_win32_error(GetLastError()).c_str());
        return 1;
    }
    const SC_HANDLE svc = OpenServiceW(scm, kServiceNameW, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (svc == nullptr) {
        const DWORD err = GetLastError();
        CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
            std::fprintf(stdout, "PlayfastService is not installed.\n");
            return 0;
        }
        std::fprintf(stderr, "playfast service uninstall: OpenService failed: %s\n", format_win32_error(err).c_str());
        return 1;
    }

    // 先尝试停掉再删除
    SERVICE_STATUS ss{};
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    const ULONGLONG deadline = GetTickCount64() + 10000;
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    while (GetTickCount64() < deadline) {
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
                == FALSE
            || ssp.dwCurrentState == SERVICE_STOPPED) {
            break;
        }
        Sleep(150);
    }

    if (DeleteService(svc) == FALSE) {
        const DWORD err = GetLastError();
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        std::fprintf(stderr, "playfast service uninstall: DeleteService failed: %s\n",
                     format_win32_error(err).c_str());
        return 1;
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    pf::win::remove_playfast_firewall_rules(current_executable_path());
    std::fprintf(stdout, "PlayfastService uninstalled.\n");
    return 0;
}

int cmd_status()
{
    const ServiceInstallState state = query_windows_service_state(kServiceNameW);
    const char *label = "unknown";
    int code = 0;
    switch (state) {
    case ServiceInstallState::not_installed:
        label = "not_installed";
        code = 4;
        break;
    case ServiceInstallState::stopped:
        label = "stopped";
        code = 3;
        break;
    case ServiceInstallState::start_pending:
        label = "start_pending";
        code = 0;
        break;
    case ServiceInstallState::stop_pending:
        label = "stop_pending";
        code = 3;
        break;
    case ServiceInstallState::running:
        label = "running";
        code = 0;
        break;
    case ServiceInstallState::unknown:
        label = "unknown";
        code = 1;
        break;
    }
    std::fprintf(stdout, "PlayfastService SCM state: %s\n", label);

    ServiceStatusSnapshot snap{};
    std::string ipc_err;
    if (ipc_query_status(kServicePipeNameW, snap, 800, ipc_err)) {
        std::fprintf(stdout,
                     "Worker IPC: online (session=%u, desktop=%s, enabled=%u, host_ready=%u, port=%u, "
                     "id=%s, connected=%u, peer=%s, inject=%u, audio=%u, clipboard=%u, disp=%u/%u)\n",
                     snap.session_id, snap.desktop_name.empty() ? "-" : snap.desktop_name.c_str(),
                     snap.enabled ? 1u : 0u, snap.host_ready ? 1u : 0u, snap.port,
                     snap.device_id.empty() ? "-" : snap.device_id.c_str(), snap.connected ? 1u : 0u,
                     snap.peer.empty() ? "-" : snap.peer.c_str(), snap.inject_input ? 1u : 0u,
                     snap.enable_audio ? 1u : 0u, snap.enable_clipboard ? 1u : 0u, snap.active_display_index + 1u,
                     snap.display_count);
        return 0;
    }
    if (state == ServiceInstallState::running) {
        std::fprintf(stdout, "Worker IPC: unavailable (%s)\n", ipc_err.c_str());
    }
    return code;
}

// ---------------------------------------------------------------------------
// Session 0 SCM 守护进程（--run）：监听会话切换并跨 Session 拉起 SYSTEM Worker
// ---------------------------------------------------------------------------

struct ScmRuntime {
    SERVICE_STATUS_HANDLE status_handle = nullptr;
    SERVICE_STATUS status{};
    HANDLE wake_event = nullptr;
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> session_changed{false};
    std::string data_dir;
};

ScmRuntime g_scm;

void set_scm_state(DWORD current_state, DWORD win32_exit_code = NO_ERROR, DWORD wait_hint_ms = 0)
{
    g_scm.status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_scm.status.dwCurrentState = current_state;
    g_scm.status.dwWin32ExitCode = win32_exit_code;
    g_scm.status.dwWaitHint = wait_hint_ms;
    if (current_state == SERVICE_RUNNING) {
        g_scm.status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    } else {
        g_scm.status.dwControlsAccepted = 0;
    }
    static DWORD checkpoint = 1;
    g_scm.status.dwCheckPoint = (current_state == SERVICE_RUNNING || current_state == SERVICE_STOPPED) ? 0 : checkpoint++;
    if (g_scm.status_handle != nullptr) {
        SetServiceStatus(g_scm.status_handle, &g_scm.status);
    }
}

DWORD WINAPI scm_control_handler(DWORD control, DWORD event_type, LPVOID /*event_data*/, LPVOID /*context*/)
{
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        g_logger.write("INF", "SCM received STOP/SHUTDOWN");
        g_scm.stop_requested.store(true, std::memory_order_release);
        set_scm_state(SERVICE_STOP_PENDING, NO_ERROR, 10000);
        if (g_scm.wake_event != nullptr) {
            SetEvent(g_scm.wake_event);
        }
        return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE:
        if (event_type == WTS_CONSOLE_CONNECT || event_type == WTS_CONSOLE_DISCONNECT
            || event_type == WTS_SESSION_LOGON || event_type == WTS_SESSION_LOGOFF
            || event_type == WTS_SESSION_UNLOCK) {
            g_logger.write("INF", "SCM session change event=" + std::to_string(event_type));
            g_scm.session_changed.store(true, std::memory_order_release);
            if (g_scm.wake_event != nullptr) {
                SetEvent(g_scm.wake_event);
            }
        }
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

struct WorkerProcess {
    HANDLE process = nullptr;
    HANDLE stop_event = nullptr;
    DWORD session_id = 0xFFFFFFFFu;
    DWORD pid = 0;
};

void stop_worker_process(WorkerProcess &w)
{
    if (w.stop_event != nullptr) {
        SetEvent(w.stop_event);
    }
    if (w.process != nullptr) {
        if (WaitForSingleObject(w.process, 6000) != WAIT_OBJECT_0) {
            g_logger.write("WRN", "worker did not exit gracefully within 6s; terminating pid=" + std::to_string(w.pid));
            TerminateProcess(w.process, 1);
            WaitForSingleObject(w.process, 2000);
        }
        CloseHandle(w.process);
        w.process = nullptr;
    }
    if (w.stop_event != nullptr) {
        CloseHandle(w.stop_event);
        w.stop_event = nullptr;
    }
    w.session_id = 0xFFFFFFFFu;
    w.pid = 0;
}

bool spawn_worker_in_session(DWORD target_session, const std::string &data_dir, WorkerProcess &out, std::string &error)
{
    static uint64_t seq = 0;
    const std::wstring exe = current_executable_path();
    if (exe.empty()) {
        error = "current_executable_path failed";
        return false;
    }

    HANDLE self_token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(),
                         TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT
                             | TOKEN_ADJUST_SESSIONID,
                         &self_token)
        == FALSE) {
        error = "OpenProcessToken failed: " + format_win32_error(GetLastError());
        return false;
    }

    HANDLE worker_token = nullptr;
    if (DuplicateTokenEx(self_token, MAXIMUM_ALLOWED, nullptr, SecurityIdentification, TokenPrimary, &worker_token)
        == FALSE) {
        error = "DuplicateTokenEx failed: " + format_win32_error(GetLastError());
        CloseHandle(self_token);
        return false;
    }
    CloseHandle(self_token);

    DWORD sid = target_session;
    if (SetTokenInformation(worker_token, TokenSessionId, &sid, sizeof(sid)) == FALSE) {
        error = "SetTokenInformation(TokenSessionId) failed: " + format_win32_error(GetLastError());
        CloseHandle(worker_token);
        return false;
    }

    const std::wstring stop_name = L"Global\\PlayfastSvcStop_" + std::to_wstring(GetCurrentProcessId()) + L"_"
        + std::to_wstring(++seq);
    HANDLE stop_evt = CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str());
    if (stop_evt == nullptr) {
        error = "CreateEventW(stop) failed: " + format_win32_error(GetLastError());
        CloseHandle(worker_token);
        return false;
    }

    std::wstring cmdline = L"\"" + exe + L"\" service --worker --data-dir \"" + utf8_to_wide(data_dir)
        + L"\" --stop-event \"" + stop_name + L"\" --parent-pid " + std::to_wstring(GetCurrentProcessId());
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    LPVOID env_block = nullptr;
    CreateEnvironmentBlock(&env_block, worker_token, FALSE);

    wchar_t desktop[] = L"winsta0\\default";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = desktop;
    PROCESS_INFORMATION pi{};

    const std::wstring work_dir = std::filesystem::path(exe).parent_path().wstring();
    const DWORD flags = CREATE_NO_WINDOW | (env_block != nullptr ? CREATE_UNICODE_ENVIRONMENT : 0u);
    const BOOL created = CreateProcessAsUserW(worker_token, exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, flags,
                                              env_block, work_dir.c_str(), &si, &pi);
    const DWORD create_err = GetLastError();
    if (env_block != nullptr) {
        DestroyEnvironmentBlock(env_block);
    }
    CloseHandle(worker_token);

    if (created == FALSE) {
        CloseHandle(stop_evt);
        error = "CreateProcessAsUserW(session=" + std::to_string(target_session)
            + ") failed: " + format_win32_error(create_err);
        return false;
    }

    CloseHandle(pi.hThread);
    out.process = pi.hProcess;
    out.stop_event = stop_evt;
    out.session_id = target_session;
    out.pid = pi.dwProcessId;
    return true;
}

void WINAPI scm_service_main(DWORD /*argc*/, LPWSTR * /*argv*/)
{
    g_logger.init(g_scm.data_dir, "service-scm.log");
    g_logger.write("INF", "PlayfastService entering ServiceMain");

    g_scm.status_handle = RegisterServiceCtrlHandlerExW(kServiceNameW, scm_control_handler, nullptr);
    if (g_scm.status_handle == nullptr) {
        g_logger.write("ERR", "RegisterServiceCtrlHandlerExW failed: " + format_win32_error(GetLastError()));
        return;
    }

    set_scm_state(SERVICE_START_PENDING, NO_ERROR, 5000);
    g_scm.wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    (void)pf::win::ensure_playfast_firewall_rules(current_executable_path());
    set_scm_state(SERVICE_RUNNING);

    WorkerProcess worker{};
    ULONGLONG next_spawn_tick = 0;

    while (!g_scm.stop_requested.load(std::memory_order_acquire)) {
        const DWORD active_session = WTSGetActiveConsoleSessionId();
        const bool valid_session = (active_session != 0xFFFFFFFFu && active_session != 0);

        // 检查现有 Worker 是否退出
        if (worker.process != nullptr && WaitForSingleObject(worker.process, 0) == WAIT_OBJECT_0) {
            DWORD exit_code = 0;
            GetExitCodeProcess(worker.process, &exit_code);
            g_logger.write("WRN", "worker pid=" + std::to_string(worker.pid) + " exited with code "
                                      + std::to_string(exit_code));
            stop_worker_process(worker);
            next_spawn_tick = GetTickCount64() + 1500;
        }

        // 若活动控制台会话切换，先停旧 Worker 再迁移到新会话
        if (worker.process != nullptr && (!valid_session || worker.session_id != active_session)) {
            g_logger.write("INF", "console session migrated from " + std::to_string(worker.session_id) + " to "
                                      + std::to_string(active_session));
            stop_worker_process(worker);
            next_spawn_tick = GetTickCount64() + 500;
        }

        // 启动新 Worker
        if (worker.process == nullptr && valid_session && GetTickCount64() >= next_spawn_tick) {
            std::string spawn_err;
            if (spawn_worker_in_session(active_session, g_scm.data_dir, worker, spawn_err)) {
                g_logger.write("INF", "spawned SYSTEM worker pid=" + std::to_string(worker.pid) + " in session "
                                          + std::to_string(active_session));
            } else {
                g_logger.write("ERR", spawn_err);
                next_spawn_tick = GetTickCount64() + 3000;
            }
        }

        g_scm.session_changed.store(false, std::memory_order_release);
        HANDLE waits[2]{};
        DWORD wait_count = 0;
        if (g_scm.wake_event != nullptr) {
            waits[wait_count++] = g_scm.wake_event;
        }
        if (worker.process != nullptr) {
            waits[wait_count++] = worker.process;
        }
        if (wait_count > 0) {
            WaitForMultipleObjects(wait_count, waits, FALSE, 1500);
        } else {
            Sleep(1000);
        }
    }

    stop_worker_process(worker);
    if (g_scm.wake_event != nullptr) {
        CloseHandle(g_scm.wake_event);
        g_scm.wake_event = nullptr;
    }
    g_logger.write("INF", "PlayfastService stopped cleanly");
    set_scm_state(SERVICE_STOPPED);
}

int run_scm_service(const std::string &data_dir)
{
    g_scm.data_dir = data_dir.empty() ? default_service_data_dir() : data_dir;
    g_scm.stop_requested.store(false, std::memory_order_release);
    g_scm.session_changed.store(false, std::memory_order_release);

    wchar_t svc_name[64]{};
    wcscpy_s(svc_name, kServiceNameW);
    SERVICE_TABLE_ENTRYW table[2]{};
    table[0].lpServiceName = svc_name;
    table[0].lpServiceProc = scm_service_main;
    table[1].lpServiceName = nullptr;
    table[1].lpServiceProc = nullptr;

    if (StartServiceCtrlDispatcherW(table) == FALSE) {
        const DWORD err = GetLastError();
        std::fprintf(stderr, "playfast service --run: StartServiceCtrlDispatcher failed: %s\n",
                     format_win32_error(err).c_str());
        return 1;
    }
    return 0;
}

} // namespace

extern "C" PF_SERVICE_API int pf_run_service(int argc, char *argv[])
{
    if (argc < 2 || argv[1] == nullptr) {
        print_usage();
        return 2;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        print_usage();
        return 0;
    }

    std::string data_dir;
    std::string seed_dir;
    bool start_after_install = false;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--start") {
            start_after_install = true;
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "playfast service: incomplete argument: %s\n", argv[i]);
            return 2;
        }
        const char *val = argv[++i];
        if (arg == "--data-dir") {
            data_dir = val;
        } else if (arg == "--seed-dir") {
            seed_dir = val;
        } else {
            std::fprintf(stderr, "playfast service: unknown argument: %s\n", argv[i - 1]);
            return 2;
        }
    }

    if (cmd == "install") {
        return cmd_install(data_dir, seed_dir, start_after_install);
    }
    if (cmd == "uninstall") {
        return cmd_uninstall();
    }
    if (cmd == "start") {
        return cmd_start();
    }
    if (cmd == "stop") {
        return cmd_stop();
    }
    if (cmd == "status") {
        return cmd_status();
    }
    if (cmd == "--run") {
        return run_scm_service(data_dir);
    }
    if (cmd == "--worker") {
        std::fprintf(stderr, "playfast service: --worker must be launched via playfast_service_worker\n");
        return 2;
    }

    std::fprintf(stderr, "playfast service: unknown subcommand: %s\n", argv[1]);
    print_usage();
    return 2;
}
