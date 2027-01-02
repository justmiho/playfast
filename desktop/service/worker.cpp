// playfast_service_worker：交互会话 SYSTEM Worker 角色模块（playfast service --worker）。
// 独立于 Session 0 守护模块（playfast_service），使常驻的 Session 0 进程不加载 host_core / OpenSSL / ngtcp2 / D3D11。

#include "playfast/builtin_server.h"
#include "playfast/core.h"
#include "service_config.h"
#include "service_ipc.h"

#if defined(PF_SERVICE_LOCAL_AGENT)
#  include "agent_tunnel.h"
#  include "miniskydive_host_win.h"
#endif

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>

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
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(PF_SERVICE_WORKER_BUILDING)
#  define PF_SERVICE_WORKER_API __declspec(dllexport)
#else
#  define PF_SERVICE_WORKER_API __declspec(dllimport)
#endif

namespace {

using namespace pf::svc;

std::atomic<bool> g_console_stop{false};

void on_console_signal(int)
{
    g_console_stop.store(true, std::memory_order_release);
}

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

const char *codec_label(pf_codec codec)
{
    switch (codec) {
    case PF_CODEC_H264:
        return "H.264";
    case PF_CODEC_HEVC:
        return "HEVC";
    case PF_CODEC_AV1:
        return "AV1";
    }
    return "none";
}

std::string format_codec_label(pf_codec codec, bool chroma_444)
{
    const char *base = codec_label(codec);
    if (!chroma_444 || std::strcmp(base, "none") == 0) {
        return base;
    }
    return std::string(base) + " 4:4:4";
}

std::string query_active_desktop_name()
{
    const HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (desk == nullptr) {
        return {};
    }
    wchar_t name[128]{};
    DWORD needed = 0;
    std::string result;
    if (GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &needed) != FALSE) {
        result = wide_to_utf8(name);
    }
    CloseDesktop(desk);
    return result;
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

void pf_core_log_sink(pf_log_level level, const char *message, void *)
{
    const char *tag = (level == PF_LOG_ERROR) ? "ERR" : (level == PF_LOG_WARNING ? "WRN" : "INF");
    g_logger.write(tag, message != nullptr ? message : "");
}

struct WorkerCommand {
    enum class Kind { none, set_config, set_identity, disconnect };
    Kind kind = Kind::none;
    ServiceConfig new_config{};
    std::string new_device_id;
    std::string new_access_code;
    bool done = false;
    bool ok = false;
    std::string error;
    ServiceStatusSnapshot reply_snapshot{};
};

#if defined(PF_SERVICE_LOCAL_AGENT)
// 为本机交互式桌面 UI 提供独立的 MiniSkydive 本地二进制管道通道（\\.\pipe\playfast_local_agent_v1）：
//   - 仅接受本机交互登录用户（PIPE_REJECT_REMOTE_CLIENTS + SY/BA/IU DACL）；
//   - 由 MiniSkydiveHostProcess 以 WTSQueryUserToken 降权拉起 Python（严禁以 SYSTEM 跑 Python）；
//   - 开启 set_protect_playfast_self(true)，在 SYSTEM SendInput 代理与 Python 执行器双端硬拦截 Playfast 自身窗口。
class LocalAgentPipeServer {
public:
    LocalAgentPipeServer() = default;
    ~LocalAgentPipeServer() { stop(); }

    void start(bool restricted_dacl)
    {
        if (thread_.joinable()) {
            return;
        }
        restricted_dacl_ = restricted_dacl;
        stop_requested_.store(false, std::memory_order_release);
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop_event_ == nullptr) {
            return;
        }
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        stop_requested_.store(true, std::memory_order_release);
        if (stop_event_ != nullptr) {
            SetEvent(stop_event_);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (stop_event_ != nullptr) {
            CloseHandle(stop_event_);
            stop_event_ = nullptr;
        }
    }

private:
    static bool overlapped_read_exact(HANDLE pipe, HANDLE stop_ev, HANDLE abort_ev, HANDLE io_ev, uint8_t *buf, size_t len)
    {
        size_t offset = 0;
        while (offset < len) {
            if (WaitForSingleObject(stop_ev, 0) == WAIT_OBJECT_0 || WaitForSingleObject(abort_ev, 0) == WAIT_OBJECT_0) {
                return false;
            }
            ResetEvent(io_ev);
            OVERLAPPED ov{};
            ov.hEvent = io_ev;
            DWORD got = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536));
            if (ReadFile(pipe, buf + offset, chunk, &got, &ov) != FALSE) {
                if (got == 0) return false;
                offset += got;
                continue;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            HANDLE waits[3] = {stop_ev, abort_ev, io_ev};
            const DWORD w = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0 + 2) {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                return false;
            }
            if (GetOverlappedResult(pipe, &ov, &got, FALSE) == FALSE || got == 0) {
                return false;
            }
            offset += got;
        }
        return true;
    }

    static bool overlapped_write_all(HANDLE pipe, HANDLE stop_ev, HANDLE abort_ev, HANDLE io_ev, const uint8_t *data, size_t len)
    {
        size_t offset = 0;
        while (offset < len) {
            if (WaitForSingleObject(stop_ev, 0) == WAIT_OBJECT_0 || WaitForSingleObject(abort_ev, 0) == WAIT_OBJECT_0) {
                return false;
            }
            ResetEvent(io_ev);
            OVERLAPPED ov{};
            ov.hEvent = io_ev;
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536));
            if (WriteFile(pipe, data + offset, chunk, &written, &ov) != FALSE) {
                if (written == 0) return false;
                offset += written;
                continue;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            HANDLE waits[3] = {stop_ev, abort_ev, io_ev};
            const DWORD w = WaitForMultipleObjects(3, waits, FALSE, 5000);
            if (w != WAIT_OBJECT_0 + 2) {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                return false;
            }
            if (GetOverlappedResult(pipe, &ov, &written, FALSE) == FALSE || written == 0) {
                return false;
            }
            offset += written;
        }
        return true;
    }

    void run()
    {
        SECURITY_ATTRIBUTES sa{};
        PSECURITY_DESCRIPTOR sd = nullptr;
        SECURITY_ATTRIBUTES *sa_ptr = nullptr;
        if (restricted_dacl_) {
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)", SDDL_REVISION_1, &sd, nullptr)
                != FALSE) {
                sa.nLength = sizeof(sa);
                sa.lpSecurityDescriptor = sd;
                sa.bInheritHandle = FALSE;
                sa_ptr = &sa;
            }
        }

        const HANDLE read_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const HANDLE write_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (read_ev == nullptr || write_ev == nullptr) {
            if (read_ev != nullptr) CloseHandle(read_ev);
            if (write_ev != nullptr) CloseHandle(write_ev);
            if (sd != nullptr) LocalFree(sd);
            return;
        }
        HANDLE pipe = INVALID_HANDLE_VALUE;

        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = CreateNamedPipeW(
                    kLocalAgentPipeNameW, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    4, 262144, 262144, 1000, sa_ptr);
                if (pipe == INVALID_HANDLE_VALUE && sa_ptr != nullptr) {
                    pipe = CreateNamedPipeW(
                        kLocalAgentPipeNameW, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                        4, 262144, 262144, 1000, nullptr);
                    sa_ptr = nullptr;
                }
                if (pipe == INVALID_HANDLE_VALUE) {
                    if (WaitForSingleObject(stop_event_, 500) == WAIT_OBJECT_0) {
                        break;
                    }
                    continue;
                }
            }

            ResetEvent(read_ev);
            OVERLAPPED ov{};
            ov.hEvent = read_ev;
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            if (connected == FALSE) {
                const DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = TRUE;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {stop_event_, read_ev};
                    const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (w == WAIT_OBJECT_0) {
                        CancelIoEx(pipe, &ov);
                        DWORD dummy = 0;
                        GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                        break;
                    }
                    if (w == WAIT_OBJECT_0 + 1) {
                        DWORD dummy = 0;
                        connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                    } else {
                        CancelIoEx(pipe, &ov);
                        DWORD dummy = 0;
                        GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    }
                }
            }

            if (connected == FALSE || stop_requested_.load(std::memory_order_acquire)) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
                continue;
            }

            const HANDLE session_abort_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (session_abort_ev == nullptr) {
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
                continue;
            }

            std::mutex write_mu;
            std::atomic<bool> session_alive{true};
            auto send_frame = [&](uint8_t kind, std::span<const uint8_t> payload) {
                if (!session_alive.load(std::memory_order_acquire) || payload.size() > pf::agent::max_payload_bytes) {
                    return;
                }
                const uint32_t len = static_cast<uint32_t>(payload.size());
                uint8_t hdr[5] = {
                    kind,
                    static_cast<uint8_t>((len >> 24) & 0xFFu),
                    static_cast<uint8_t>((len >> 16) & 0xFFu),
                    static_cast<uint8_t>((len >> 8) & 0xFFu),
                    static_cast<uint8_t>(len & 0xFFu),
                };
                std::lock_guard<std::mutex> lock(write_mu);
                if (!session_alive.load(std::memory_order_acquire)) {
                    return;
                }
                if (!overlapped_write_all(pipe, stop_event_, session_abort_ev, write_ev, hdr, sizeof(hdr))
                    || (!payload.empty()
                        && !overlapped_write_all(pipe, stop_event_, session_abort_ev, write_ev, payload.data(),
                                                 payload.size()))) {
                    session_alive.store(false, std::memory_order_release);
                    SetEvent(session_abort_ev);
                    CancelIoEx(pipe, nullptr);
                }
            };

            auto local_proc = std::make_unique<pf::agent::MiniSkydiveHostProcess>(
                [&](uint8_t kind, std::vector<uint8_t> payload) {
                    send_frame(kind, std::span<const uint8_t>(payload.data(), payload.size()));
                });
            local_proc->set_protect_playfast_self(true);

            const std::string status_json =
                local_proc->is_available() ? "{\"available\":true}" : "{\"available\":false}";
            send_frame(pf::agent::msg_host_status,
                       std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(status_json.data()),
                                                status_json.size()));

            uint8_t hdr[5]{};
            while (!stop_requested_.load(std::memory_order_acquire) && session_alive.load(std::memory_order_acquire)) {
                if (!overlapped_read_exact(pipe, stop_event_, session_abort_ev, read_ev, hdr, sizeof(hdr))) {
                    break;
                }
                const uint8_t kind = hdr[0];
                const uint32_t len = (static_cast<uint32_t>(hdr[1]) << 24) |
                                     (static_cast<uint32_t>(hdr[2]) << 16) |
                                     (static_cast<uint32_t>(hdr[3]) << 8) |
                                     static_cast<uint32_t>(hdr[4]);
                if (len > pf::agent::max_payload_bytes) {
                    break;
                }
                std::vector<uint8_t> payload(len);
                if (len > 0 && !overlapped_read_exact(pipe, stop_event_, session_abort_ev, read_ev, payload.data(), len)) {
                    break;
                }
                if (kind == pf::agent::msg_ws_json || kind == pf::agent::msg_ws_audio
                    || kind == pf::agent::msg_rpc_request || kind == pf::agent::msg_host_display_sync) {
                    local_proc->send(kind, std::span<const uint8_t>(payload.data(), payload.size()));
                }
            }

            session_alive.store(false, std::memory_order_release);
            SetEvent(session_abort_ev);
            CancelIoEx(pipe, nullptr);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            CloseHandle(session_abort_ev);

            // Reap the old Python host asynchronously so the pipe server immediately accepts a reconnect.
            if (teardown_thread_.joinable()) {
                teardown_thread_.join();
            }
            teardown_thread_ = std::thread([proc = std::move(local_proc)]() mutable {
                if (proc) {
                    proc->stop();
                    proc.reset();
                }
            });
        }

        if (teardown_thread_.joinable()) {
            teardown_thread_.join();
        }

        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
        if (read_ev != nullptr) {
            CloseHandle(read_ev);
        }
        if (write_ev != nullptr) {
            CloseHandle(write_ev);
        }
        if (sd != nullptr) {
            LocalFree(sd);
        }
    }

    bool restricted_dacl_ = true;
    HANDLE stop_event_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    std::thread thread_;
    std::thread teardown_thread_;
};
#endif

int run_worker(const std::string &raw_data_dir, const std::wstring &pipe_name, const std::wstring &stop_event_name,
               DWORD parent_pid, bool follow_input_desktop, bool restricted_dacl, bool allow_builtin_server)
{
    const std::string data_dir = raw_data_dir.empty() ? default_service_data_dir() : raw_data_dir;
    g_logger.init(data_dir, "service-worker.log");
    pf_set_log_callback(pf_core_log_sink, nullptr);

    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    g_logger.write("INF", "worker starting in session " + std::to_string(session_id) + ", data_dir=" + data_dir);

    std::signal(SIGINT, on_console_signal);
    std::signal(SIGTERM, on_console_signal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, on_console_signal);
#endif

    HANDLE stop_event = nullptr;
    if (!stop_event_name.empty()) {
        stop_event = OpenEventW(SYNCHRONIZE, FALSE, stop_event_name.c_str());
        if (stop_event == nullptr) {
            stop_event = CreateEventW(nullptr, TRUE, FALSE, stop_event_name.c_str());
        }
    }
    HANDLE parent_proc = nullptr;
    if (parent_pid != 0) {
        parent_proc = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    }

    ServiceConfig cfg{};
    std::string cfg_err;
    if (!load_service_config(data_dir, cfg, cfg_err)) {
        cfg.enabled = false;
        g_logger.write("ERR", "service configuration failed: " + cfg_err + " (listening disabled)");
    }

    // 缓存持久身份，仅启动时与 SET_IDENTITY 写盘后刷新，避免 host 停用期间 10 Hz 读盘 + OpenSSL 验签。
    pf_host_identity cached_identity{};
    bool has_cached_identity = (pf_get_host_identity(data_dir.c_str(), &cached_identity) == PF_OK);

    std::mutex state_mu;
    std::condition_variable cmd_done_cv;
    ServiceStatusSnapshot cached_snapshot{};
    cached_snapshot.service_running = true;
    cached_snapshot.enabled = cfg.enabled;
    cached_snapshot.inject_input = cfg.inject_input;
    cached_snapshot.enable_audio = cfg.enable_audio;
    cached_snapshot.enable_clipboard = cfg.enable_clipboard;
    cached_snapshot.port = cfg.port;
    cached_snapshot.device_id = cached_identity.device_id;
    cached_snapshot.access_code = cached_identity.access_code;
    cached_snapshot.cert_fingerprint = cached_identity.cert_fingerprint;
    cached_snapshot.session_id = session_id;
    cached_snapshot.desktop_name = query_active_desktop_name();
    cached_snapshot.error_text = cfg_err;

    WorkerCommand pending_cmd{};
    std::mutex cmd_submit_mu;

    auto dispatch_ipc = [&](std::string_view req) -> std::string {
        while (!req.empty() && (req.back() == '\r' || req.back() == '\n' || req.back() == ' ')) {
            req.remove_suffix(1);
        }
        if (req == "PING") {
            return "OK pong=1";
        }
        if (req == "STATUS") {
            const std::lock_guard<std::mutex> lock(state_mu);
            return format_status_response(cached_snapshot);
        }
        if (req.rfind("PREPARE_ENROLL ", 0) == 0) {
            std::string uname;
            uint64_t ts_ms = 0;
            size_t pos = 15;
            while (pos < req.size()) {
                while (pos < req.size() && req[pos] == ' ') {
                    ++pos;
                }
                size_t end = req.find(' ', pos);
                if (end == std::string_view::npos) {
                    end = req.size();
                }
                const std::string_view tok = req.substr(pos, end - pos);
                pos = end;
                const size_t eq = tok.find('=');
                if (eq != std::string_view::npos) {
                    const std::string_view k = tok.substr(0, eq);
                    const std::string v = unescape_ipc_value(tok.substr(eq + 1));
                    if (k == "username") {
                        uname = v;
                    } else if (k == "ts_ms") {
                        ts_ms = static_cast<uint64_t>(std::strtoull(v.c_str(), nullptr, 10));
                    }
                }
            }
            pf_host_identity hid{};
            char owner_sec[64]{};
            char pub_hex[160]{};
            char sig_hex[256]{};
            if (uname.empty() || ts_ms == 0
                || pf_get_host_identity(data_dir.c_str(), &hid) != PF_OK
                || pf_get_host_owner_secret(data_dir.c_str(), owner_sec, sizeof(owner_sec)) != PF_OK
                || pf_build_host_enrollment_proof(data_dir.c_str(), uname.c_str(), ts_ms, pub_hex, sizeof(pub_hex),
                                                  sig_hex, sizeof(sig_hex))
                    != PF_OK) {
                return "ERR reason=" + escape_ipc_value("failed to sign service host enrollment proof");
            }
            return "OK device_id=" + escape_ipc_value(hid.device_id)
                + " cert_fp=" + escape_ipc_value(hid.cert_fingerprint)
                + " owner_secret=" + escape_ipc_value(owner_sec)
                + " pubkey_hex=" + escape_ipc_value(pub_hex)
                + " sig_hex=" + escape_ipc_value(sig_hex);
        }
        // Do not overwrite a damaged configuration during the UI's automatic server sync.
        if (!cfg_err.empty()) {
            return "ERR reason=" + escape_ipc_value(cfg_err);
        }

        // 写操作统一序列化投递给 Worker 主线程执行，绝不跨线程并发触碰 pf_host。
        const std::lock_guard<std::mutex> submit_lock(cmd_submit_mu);
        WorkerCommand cmd{};
        if (req == "DISCONNECT") {
            cmd.kind = WorkerCommand::Kind::disconnect;
        } else if (req.rfind("SET_CONFIG ", 0) == 0) {
            cmd.kind = WorkerCommand::Kind::set_config;
            {
                const std::lock_guard<std::mutex> lock(state_mu);
                cmd.new_config = cfg;
            }
            size_t pos = 11;
            while (pos < req.size()) {
                while (pos < req.size() && req[pos] == ' ') {
                    ++pos;
                }
                size_t end = req.find(' ', pos);
                if (end == std::string_view::npos) {
                    end = req.size();
                }
                const std::string_view tok = req.substr(pos, end - pos);
                pos = end;
                const size_t eq = tok.find('=');
                if (eq == std::string_view::npos) {
                    continue;
                }
                const std::string_view k = tok.substr(0, eq);
                const std::string_view v = tok.substr(eq + 1);
                const bool flag = (v == "1" || v == "true");
                if (k == "enabled") {
                    cmd.new_config.enabled = flag;
                } else if (k == "inject") {
                    cmd.new_config.inject_input = flag;
                } else if (k == "audio") {
                    cmd.new_config.enable_audio = flag;
                } else if (k == "clipboard") {
                    cmd.new_config.enable_clipboard = flag;
                } else if (k == "local_hold") {
                    unsigned long hold_val = 0;
                    char *end_ptr = nullptr;
                    const std::string hold_str(v);
                    hold_val = std::strtoul(hold_str.c_str(), &end_ptr, 10);
                    if (end_ptr != hold_str.c_str() && *end_ptr == '\0' && hold_val <= 60000ul) {
                        cmd.new_config.local_hold_ms = static_cast<uint32_t>(hold_val);
                    }
                } else if (k == "server") {
                    cmd.new_config.server_address = unescape_ipc_value(v);
                } else if (k == "server_key") {
                    cmd.new_config.server_key = unescape_ipc_value(v);
                }
            }
        } else if (req.rfind("SET_IDENTITY", 0) == 0) {
            cmd.kind = WorkerCommand::Kind::set_identity;
            size_t pos = 12;
            while (pos < req.size()) {
                while (pos < req.size() && req[pos] == ' ') {
                    ++pos;
                }
                size_t end = req.find(' ', pos);
                if (end == std::string_view::npos) {
                    end = req.size();
                }
                const std::string_view tok = req.substr(pos, end - pos);
                pos = end;
                const size_t eq = tok.find('=');
                if (eq == std::string_view::npos) {
                    continue;
                }
                const std::string_view k = tok.substr(0, eq);
                const std::string val = unescape_ipc_value(tok.substr(eq + 1));
                if (k == "id") {
                    cmd.new_device_id = val;
                } else if (k == "code") {
                    cmd.new_access_code = val;
                }
            }
            if (cmd.new_device_id.empty() && cmd.new_access_code.empty()) {
                return "ERR reason=" + escape_ipc_value("missing id or code");
            }
        } else {
            return "ERR reason=" + escape_ipc_value("unknown command");
        }

        {
            std::unique_lock<std::mutex> lock(state_mu);
            pending_cmd = std::move(cmd);
            const bool completed = cmd_done_cv.wait_for(lock, std::chrono::seconds(5),
                                                        [&] { return pending_cmd.done || g_console_stop.load(); });
            if (!completed || !pending_cmd.done) {
                pending_cmd.kind = WorkerCommand::Kind::none;
                return "ERR reason=" + escape_ipc_value("worker command timeout");
            }
            if (!pending_cmd.ok) {
                const std::string err_msg = pending_cmd.error;
                pending_cmd.kind = WorkerCommand::Kind::none;
                return "ERR reason=" + escape_ipc_value(err_msg);
            }
            const ServiceStatusSnapshot snap = pending_cmd.reply_snapshot;
            pending_cmd.kind = WorkerCommand::Kind::none;
            return format_status_response(snap);
        }
    };

    ServicePipeServer pipe_server;
    std::string pipe_err;
    if (!pipe_server.start(pipe_name, dispatch_ipc, restricted_dacl, pipe_err)) {
        g_logger.write("ERR", "ServicePipeServer failed: " + pipe_err);
        if (stop_event != nullptr) {
            CloseHandle(stop_event);
        }
        if (parent_proc != nullptr) {
            CloseHandle(parent_proc);
        }
        return 1;
    }
    g_logger.write("INF", "IPC pipe server ready");

    pf_host *host = nullptr;
    pf_host_status prev_status{};
    auto last_rate_time = std::chrono::steady_clock::now();
    auto next_retry_time = std::chrono::steady_clock::now();
    double last_fps = 0.0;
    double last_kbps = 0.0;
    std::string host_error;

    auto destroy_host = [&]() {
        if (host != nullptr) {
            pf_host_destroy(host);
            host = nullptr;
        }
        prev_status = {};
        last_fps = 0.0;
        last_kbps = 0.0;
    };

    auto start_host = [&]() -> bool {
        destroy_host();
        host_error.clear();
        if (!cfg.enabled) {
            return true;
        }
        pf_host_config hc{};
        hc.bind_address = cfg.bind_address.empty() ? "0.0.0.0" : cfg.bind_address.c_str();
        hc.port = cfg.port;
        hc.capture_output = cfg.capture_output;
        hc.chroma = cfg.chroma;
        hc.bitrate_kbps = cfg.bitrate_kbps;
        hc.data_dir = data_dir.c_str();
        hc.inject_input = cfg.inject_input ? 1u : 0u;
        hc.enable_audio = cfg.enable_audio ? 1u : 0u;
        hc.disable_clipboard = cfg.enable_clipboard ? 0u : 1u;
        hc.follow_input_desktop = follow_input_desktop ? 1u : 0u;
        if (cfg.local_hold_ms == 0) {
            hc.disable_local_input_hold = 1u;
        } else {
            hc.local_input_hold_ms = cfg.local_hold_ms;
        }
        (void)allow_builtin_server;
        const std::string effective_server_address =
            (!cfg.server_address.empty() && !cfg.server_key.empty()) ? cfg.server_address : std::string();
        const std::string effective_server_key =
            (!cfg.server_address.empty() && !cfg.server_key.empty()) ? cfg.server_key : std::string();
        hc.server_address = effective_server_address.empty() ? nullptr : effective_server_address.c_str();
        hc.server_key = effective_server_key.empty() ? nullptr : effective_server_key.c_str();
        hc.disable_abr = cfg.disable_abr ? 1u : 0u;
        hc.min_bitrate_kbps = cfg.min_bitrate_kbps;
        char detail[512]{};
        const pf_result r = pf_host_create_with_error(&hc, &host, detail, sizeof(detail));
        if (r != PF_OK) {
            host = nullptr;
            host_error = detail[0] ? detail : pf_result_string(r);
            g_logger.write("ERR", "pf_host_create failed: " + host_error);
            next_retry_time = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            return false;
        }
        pf_host_get_status(host, &prev_status);
        last_rate_time = std::chrono::steady_clock::now();
        g_logger.write("INF", "pf_host ready on port " + std::to_string(prev_status.port) + ", id="
                                  + std::string(prev_status.device_id));
        return true;
    };

    auto build_snapshot = [&]() -> ServiceStatusSnapshot {
        ServiceStatusSnapshot s{};
        s.service_running = true;
        s.enabled = cfg.enabled;
        s.inject_input = cfg.inject_input;
        s.enable_audio = cfg.enable_audio;
        s.enable_clipboard = cfg.enable_clipboard;
        s.local_hold_ms = cfg.local_hold_ms;
        s.port = cfg.port;
        s.session_id = session_id;
        s.desktop_name = query_active_desktop_name();
        s.error_text = cfg_err.empty() ? host_error : cfg_err;

        if (host != nullptr) {
            pf_host_status st{};
            const pf_result r = pf_host_get_status(host, &st);
            if (r == PF_OK) {
                s.host_ready = true;
                s.port = st.port;
                s.device_id = st.device_id;
                s.access_code = st.access_code;
                s.cert_fingerprint = st.cert_fingerprint;
                s.connected = (st.client_connected != 0);
                s.peer = st.client_address;
                s.codec = format_codec_label(st.negotiated_codec, st.negotiated_chroma_444 != 0);
                s.fps = last_fps;
                s.kbps = last_kbps;
                s.active_display_index = st.active_display_index;
                s.display_count = st.display_count;
                s.inputs_received = st.input_events_received;
                s.local_input_blocked = (st.local_input_blocked != 0);
                s.local_input_remaining_ms = st.local_input_remaining_ms;
                s.inputs_suppressed = st.input_events_suppressed;
                s.signaling_online = (st.signaling_online != 0);
                return s;
            }
            host_error = std::string(pf_result_string(r)) + ": " + pf_host_last_error(host);
            g_logger.write("ERR", "pf_host fatal status: " + host_error);
            destroy_host();
            next_retry_time = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            s.error_text = host_error;
        }

        // 未启动 host 时直接返回缓存的持久身份（不再每 100 ms 读盘与 OpenSSL 验签）。
        if (has_cached_identity) {
            s.device_id = cached_identity.device_id;
            s.access_code = cached_identity.access_code;
            s.cert_fingerprint = cached_identity.cert_fingerprint;
        }
        return s;
    };

    start_host();
    {
        const std::lock_guard<std::mutex> lock(state_mu);
        cached_snapshot = build_snapshot();
    }

#if defined(PF_SERVICE_LOCAL_AGENT)
    LocalAgentPipeServer local_agent_pipe;
    if (restricted_dacl) {
        local_agent_pipe.start(restricted_dacl);
    }
#endif

    auto should_stop = [&]() -> bool {
        if (g_console_stop.load(std::memory_order_acquire)) {
            return true;
        }
        if (stop_event != nullptr && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
            return true;
        }
        if (parent_proc != nullptr && WaitForSingleObject(parent_proc, 0) == WAIT_OBJECT_0) {
            g_logger.write("WRN", "parent SCM process exited; stopping worker");
            return true;
        }
        return false;
    };

    while (!should_stop()) {
        // 1. 处理 IPC 发来的写命令
        bool has_cmd = false;
        WorkerCommand::Kind kind = WorkerCommand::Kind::none;
        ServiceConfig next_cfg{};
        std::string next_id;
        std::string next_code;
        {
            const std::lock_guard<std::mutex> lock(state_mu);
            if (pending_cmd.kind != WorkerCommand::Kind::none && !pending_cmd.done) {
                has_cmd = true;
                kind = pending_cmd.kind;
                next_cfg = pending_cmd.new_config;
                next_id = pending_cmd.new_device_id;
                next_code = pending_cmd.new_access_code;
            }
        }

        if (has_cmd) {
            bool ok = true;
            std::string err;
            if (kind == WorkerCommand::Kind::disconnect) {
                if (host != nullptr) {
                    pf_host_disconnect_client(host);
                }
            } else if (kind == WorkerCommand::Kind::set_config) {
                const bool changed = (next_cfg.enabled != cfg.enabled || next_cfg.inject_input != cfg.inject_input
                                      || next_cfg.enable_audio != cfg.enable_audio
                                      || next_cfg.enable_clipboard != cfg.enable_clipboard
                                      || next_cfg.local_hold_ms != cfg.local_hold_ms
                                      || next_cfg.server_address != cfg.server_address
                                      || next_cfg.server_key != cfg.server_key);
                if (!save_service_config(data_dir, next_cfg, err)) {
                    ok = false;
                } else {
                    cfg = next_cfg;
                    if (changed || (cfg.enabled && host == nullptr)) {
                        start_host();
                    }
                }
            } else if (kind == WorkerCommand::Kind::set_identity) {
                const pf_result r = pf_set_host_identity(
                    data_dir.c_str(), next_id.empty() ? nullptr : next_id.c_str(),
                    next_code.empty() ? nullptr : next_code.c_str());
                if (r != PF_OK) {
                    ok = false;
                    err = pf_result_string(r);
                } else {
                    has_cached_identity = (pf_get_host_identity(data_dir.c_str(), &cached_identity) == PF_OK);
                    if (cfg.enabled) {
                        start_host();
                    }
                }
            }

            const ServiceStatusSnapshot snap = build_snapshot();
            {
                const std::lock_guard<std::mutex> lock(state_mu);
                cached_snapshot = snap;
                pending_cmd.ok = ok;
                pending_cmd.error = err;
                pending_cmd.reply_snapshot = snap;
                pending_cmd.done = true;
            }
            cmd_done_cv.notify_all();
        }

        // 2. 若启用但 host 未就绪，按退避自动重试拉起（适配开机时 GPU / 桌面尚未完成初始化）
        const auto now = std::chrono::steady_clock::now();
        if (cfg.enabled && host == nullptr && now >= next_retry_time) {
            start_host();
        }

        // 3. 周期性计算 fps / kbps 并刷新快照
        if (host != nullptr) {
            const double sec = std::chrono::duration<double>(now - last_rate_time).count();
            if (sec >= 1.0) {
                pf_host_status st{};
                if (pf_host_get_status(host, &st) == PF_OK) {
                    if (st.client_connected != 0) {
                        last_fps = static_cast<double>(st.frames_sent - prev_status.frames_sent) / sec;
                        last_kbps = static_cast<double>(st.bytes_sent - prev_status.bytes_sent) * 8.0 / 1000.0 / sec;
                    } else {
                        last_fps = 0.0;
                        last_kbps = 0.0;
                    }
                    prev_status = st;
                    last_rate_time = now;
                }
            }
        }

        const ServiceStatusSnapshot snap = build_snapshot();
        {
            const std::lock_guard<std::mutex> lock(state_mu);
            cached_snapshot = snap;
        }

        Sleep(100);
    }

    g_logger.write("INF", "worker shutting down");
#if defined(PF_SERVICE_LOCAL_AGENT)
    local_agent_pipe.stop();
#endif
    pipe_server.stop();
    destroy_host();
    if (stop_event != nullptr) {
        CloseHandle(stop_event);
    }
    if (parent_proc != nullptr) {
        CloseHandle(parent_proc);
    }
    return 0;
}

} // namespace

extern "C" PF_SERVICE_WORKER_API int pf_run_service_worker(int argc, char *argv[])
{
    g_console_stop.store(false, std::memory_order_release);
    std::string data_dir;
    std::wstring pipe_name = kServicePipeNameW;
    std::wstring stop_event_name;
    DWORD parent_pid = 0;
    bool follow_desktop = true;
    bool allow_builtin_server = true;
    bool custom_pipe = false;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--no-follow-desktop") {
            follow_desktop = false;
            continue;
        }
        if (arg == "--no-builtin-server") {
            allow_builtin_server = false;
            continue;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "playfast service --worker: incomplete argument: %s\n", argv[i]);
            return 2;
        }
        const char *val = argv[++i];
        if (arg == "--data-dir") {
            data_dir = val;
        } else if (arg == "--pipe") {
            pipe_name = utf8_to_wide(val);
            custom_pipe = true;
        } else if (arg == "--stop-event") {
            stop_event_name = utf8_to_wide(val);
        } else if (arg == "--parent-pid") {
            parent_pid = static_cast<DWORD>(std::strtoul(val, nullptr, 10));
        } else {
            std::fprintf(stderr, "playfast service --worker: unknown argument: %s\n", argv[i - 1]);
            return 2;
        }
    }

    return run_worker(data_dir, pipe_name, stop_event_name, parent_pid, follow_desktop, !custom_pipe,
                      allow_builtin_server);
}
