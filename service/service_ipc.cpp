#include "service_ipc.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <sstream>
#include <vector>

namespace pf::svc {

namespace {

int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool parse_u64(std::string_view sv, uint64_t &out)
{
    if (sv.empty()) {
        return false;
    }
    std::string s(sv);
    char *end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(v);
    return true;
}

bool parse_double(std::string_view sv, double &out)
{
    if (sv.empty()) {
        return false;
    }
    std::string s(sv);
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0') {
        return false;
    }
    out = v;
    return true;
}

bool overlapped_read_chunk(HANDLE pipe, HANDLE stop_event, HANDLE io_event, char *buf, DWORD cap, DWORD &out_read,
                           DWORD timeout_ms)
{
    out_read = 0;
    ResetEvent(io_event);
    OVERLAPPED ov{};
    ov.hEvent = io_event;

    if (ReadFile(pipe, buf, cap, &out_read, &ov) != FALSE) {
        return out_read > 0;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_IO_PENDING) {
        return false;
    }
    HANDLE waits[2] = {stop_event, io_event};
    const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeout_ms);
    if (w != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, &ov);
        DWORD dummy = 0;
        GetOverlappedResult(pipe, &ov, &dummy, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &ov, &out_read, FALSE) != FALSE && out_read > 0;
}

bool overlapped_write_all(HANDLE pipe, HANDLE stop_event, HANDLE io_event, const char *data, size_t len,
                          DWORD timeout_ms)
{
    size_t offset = 0;
    while (offset < len) {
        ResetEvent(io_event);
        OVERLAPPED ov{};
        ov.hEvent = io_event;
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 65536));
        if (WriteFile(pipe, data + offset, chunk, &written, &ov) != FALSE) {
            offset += written;
            continue;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            return false;
        }
        HANDLE waits[2] = {stop_event, io_event};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeout_ms);
        if (w != WAIT_OBJECT_0 + 1) {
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

} // namespace

std::string escape_ipc_value(std::string_view raw)
{
    if (raw.empty()) {
        return "-";
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(raw.size() + 8);
    for (const char ch : raw) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == '%' || c == '=' || c == 0x7F) {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0Fu]);
            out.push_back(kHex[c & 0x0Fu]);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string unescape_ipc_value(std::string_view escaped)
{
    if (escaped == "-") {
        return {};
    }
    std::string out;
    out.reserve(escaped.size());
    for (size_t i = 0; i < escaped.size(); ++i) {
        if (escaped[i] == '%' && i + 2 < escaped.size()) {
            const int hi = hex_digit(escaped[i + 1]);
            const int lo = hex_digit(escaped[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(escaped[i]);
    }
    return out;
}

std::string format_status_response(const ServiceStatusSnapshot &s)
{
    char num_buf[256];
    std::snprintf(num_buf, sizeof(num_buf), "fps=%.1f kbps=%.0f", s.fps, s.kbps);

    std::ostringstream oss;
    oss << "OK"
        << " running=" << (s.service_running ? 1 : 0)
        << " enabled=" << (s.enabled ? 1 : 0)
        << " host_ready=" << (s.host_ready ? 1 : 0)
        << " connected=" << (s.connected ? 1 : 0)
        << " peer=" << escape_ipc_value(s.peer)
        << " codec=" << escape_ipc_value(s.codec.empty() ? "none" : s.codec)
        << " " << num_buf
        << " port=" << s.port
        << " id=" << escape_ipc_value(s.device_id)
        << " code=" << escape_ipc_value(s.access_code)
        << " fp=" << escape_ipc_value(s.cert_fingerprint)
        << " inject=" << (s.inject_input ? 1 : 0)
        << " audio=" << (s.enable_audio ? 1 : 0)
        << " clipboard=" << (s.enable_clipboard ? 1 : 0)
        << " local_hold=" << s.local_hold_ms
        << " disp=" << (s.active_display_index + 1u) << "/" << s.display_count
        << " inputs=" << s.inputs_received
        << " local_block=" << (s.local_input_blocked ? 1 : 0)
        << " local_rem_ms=" << s.local_input_remaining_ms
        << " suppressed=" << s.inputs_suppressed
        << " session_id=" << s.session_id
        << " sig=" << (s.signaling_online ? 1 : 0)
        << " desktop=" << escape_ipc_value(s.desktop_name)
        << " error=" << escape_ipc_value(s.error_text);
    return oss.str();
}

bool parse_status_response(std::string_view line, ServiceStatusSnapshot &out, std::string &err_reason)
{
    out = ServiceStatusSnapshot{};
    err_reason.clear();

    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.remove_suffix(1);
    }
    if (line.rfind("ERR", 0) == 0) {
        const size_t pos = line.find("reason=");
        if (pos != std::string_view::npos) {
            err_reason = unescape_ipc_value(line.substr(pos + 7));
        } else {
            err_reason = std::string(line);
        }
        return false;
    }
    if (line != "OK" && line.rfind("OK ", 0) != 0) {
        err_reason = "unexpected response: " + std::string(line);
        return false;
    }

    size_t pos = (line.size() > 2) ? 3 : line.size();
    while (pos < line.size()) {
        while (pos < line.size() && line[pos] == ' ') {
            ++pos;
        }
        if (pos >= line.size()) {
            break;
        }
        size_t end = line.find(' ', pos);
        if (end == std::string_view::npos) {
            end = line.size();
        }
        const std::string_view token = line.substr(pos, end - pos);
        pos = end;

        const size_t eq = token.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view key = token.substr(0, eq);
        const std::string_view val = token.substr(eq + 1);
        uint64_t u = 0;
        double d = 0.0;

        if (key == "running" && parse_u64(val, u)) {
            out.service_running = (u != 0);
        } else if (key == "enabled" && parse_u64(val, u)) {
            out.enabled = (u != 0);
        } else if (key == "host_ready" && parse_u64(val, u)) {
            out.host_ready = (u != 0);
        } else if (key == "connected" && parse_u64(val, u)) {
            out.connected = (u != 0);
        } else if (key == "peer") {
            out.peer = unescape_ipc_value(val);
        } else if (key == "codec") {
            out.codec = unescape_ipc_value(val);
            if (out.codec == "none") {
                out.codec.clear();
            }
        } else if (key == "fps" && parse_double(val, d)) {
            out.fps = d;
        } else if (key == "kbps" && parse_double(val, d)) {
            out.kbps = d;
        } else if (key == "port" && parse_u64(val, u) && u <= 65535) {
            out.port = static_cast<uint16_t>(u);
        } else if (key == "id") {
            out.device_id = unescape_ipc_value(val);
        } else if (key == "code") {
            out.access_code = unescape_ipc_value(val);
        } else if (key == "fp") {
            out.cert_fingerprint = unescape_ipc_value(val);
        } else if (key == "inject" && parse_u64(val, u)) {
            out.inject_input = (u != 0);
        } else if (key == "audio" && parse_u64(val, u)) {
            out.enable_audio = (u != 0);
        } else if (key == "clipboard" && parse_u64(val, u)) {
            out.enable_clipboard = (u != 0);
        } else if (key == "local_hold" && parse_u64(val, u) && u <= 60000) {
            out.local_hold_ms = static_cast<uint32_t>(u);
        } else if (key == "disp") {
            const size_t slash = val.find('/');
            if (slash != std::string_view::npos) {
                uint64_t active_one = 1;
                uint64_t total = 0;
                if (parse_u64(val.substr(0, slash), active_one) && parse_u64(val.substr(slash + 1), total)) {
                    out.active_display_index = active_one > 0 ? static_cast<uint32_t>(active_one - 1) : 0u;
                    out.display_count = static_cast<uint32_t>(total);
                }
            }
        } else if (key == "inputs" && parse_u64(val, u)) {
            out.inputs_received = u;
        } else if (key == "local_block" && parse_u64(val, u)) {
            out.local_input_blocked = (u != 0);
        } else if (key == "local_rem_ms" && parse_u64(val, u)) {
            out.local_input_remaining_ms = static_cast<uint32_t>(u);
        } else if (key == "suppressed" && parse_u64(val, u)) {
            out.inputs_suppressed = u;
        } else if (key == "session_id" && parse_u64(val, u)) {
            out.session_id = static_cast<uint32_t>(u);
        } else if (key == "sig" && parse_u64(val, u)) {
            out.signaling_online = (u != 0);
        } else if (key == "desktop") {
            out.desktop_name = unescape_ipc_value(val);
        } else if (key == "error") {
            out.error_text = unescape_ipc_value(val);
        }
    }
    return true;
}

ServiceInstallState query_windows_service_state(const wchar_t *service_name)
{
    const SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr) {
        return ServiceInstallState::unknown;
    }
    const SC_HANDLE svc = OpenServiceW(scm, service_name, SERVICE_QUERY_STATUS);
    if (svc == nullptr) {
        const DWORD err = GetLastError();
        CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
            return ServiceInstallState::not_installed;
        }
        return ServiceInstallState::unknown;
    }

    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    ServiceInstallState state = ServiceInstallState::unknown;
    if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)
        != FALSE) {
        switch (ssp.dwCurrentState) {
        case SERVICE_RUNNING:
            state = ServiceInstallState::running;
            break;
        case SERVICE_START_PENDING:
            state = ServiceInstallState::start_pending;
            break;
        case SERVICE_STOP_PENDING:
            state = ServiceInstallState::stop_pending;
            break;
        case SERVICE_STOPPED:
        case SERVICE_PAUSED:
        default:
            state = ServiceInstallState::stopped;
            break;
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return state;
}

bool send_pipe_request(const std::wstring &pipe_name, std::string_view request_line, std::string &response_line,
                       uint32_t timeout_ms, std::string &error)
{
    response_line.clear();
    if (request_line.empty() || request_line.size() >= kMaxIpcLineBytes - 1) {
        error = "invalid IPC request length";
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (true) {
        pipe = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                error = "service pipe busy timeout";
                return false;
            }
            const DWORD remain = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 250));
            WaitNamedPipeW(pipe_name.c_str(), remain);
            continue;
        }
        error = "cannot connect to service pipe (err=" + std::to_string(err) + ")";
        return false;
    }

    const HANDLE io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (io_event == nullptr) {
        CloseHandle(pipe);
        error = "CreateEventW failed";
        return false;
    }

    auto remaining_ms = [&]() -> DWORD {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            return 1;
        }
        return static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 60000));
    };

    std::string payload(request_line);
    if (payload.back() != '\n') {
        payload.push_back('\n');
    }

    // 发送整条请求行
    bool ok = true;
    size_t sent = 0;
    while (sent < payload.size()) {
        ResetEvent(io_event);
        OVERLAPPED ov{};
        ov.hEvent = io_event;
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(payload.size() - sent);
        if (WriteFile(pipe, payload.data() + sent, chunk, &written, &ov) != FALSE) {
            sent += written;
            continue;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            error = "WriteFile failed (err=" + std::to_string(err) + ")";
            ok = false;
            break;
        }
        const DWORD w = WaitForSingleObject(io_event, remaining_ms());
        if (w != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            error = "pipe write timeout";
            ok = false;
            break;
        }
        if (GetOverlappedResult(pipe, &ov, &written, FALSE) == FALSE || written == 0) {
            error = "pipe write failed";
            ok = false;
            break;
        }
        sent += written;
    }

    // 读取单行响应
    if (ok) {
        char buf[512];
        while (response_line.size() < kMaxIpcLineBytes) {
            ResetEvent(io_event);
            OVERLAPPED ov{};
            ov.hEvent = io_event;
            DWORD got = 0;
            BOOL r = ReadFile(pipe, buf, sizeof(buf), &got, &ov);
            if (r == FALSE) {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    const DWORD w = WaitForSingleObject(io_event, remaining_ms());
                    if (w != WAIT_OBJECT_0) {
                        CancelIoEx(pipe, &ov);
                        DWORD dummy = 0;
                        GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                        error = "pipe read timeout";
                        ok = false;
                        break;
                    }
                    r = GetOverlappedResult(pipe, &ov, &got, FALSE);
                } else if (err == ERROR_BROKEN_PIPE && !response_line.empty()) {
                    break;
                } else {
                    error = "ReadFile failed (err=" + std::to_string(err) + ")";
                    ok = false;
                    break;
                }
            }
            if (r == FALSE || got == 0) {
                break;
            }
            response_line.append(buf, got);
            const size_t nl = response_line.find('\n');
            if (nl != std::string::npos) {
                response_line.resize(nl);
                break;
            }
        }
        while (!response_line.empty() && (response_line.back() == '\r' || response_line.back() == '\n')) {
            response_line.pop_back();
        }
        if (ok && response_line.empty()) {
            error = "empty pipe response";
            ok = false;
        }
    }

    CloseHandle(io_event);
    CloseHandle(pipe);
    return ok;
}

bool ipc_query_status(const std::wstring &pipe_name, ServiceStatusSnapshot &out, uint32_t timeout_ms,
                      std::string &error)
{
    std::string resp;
    if (!send_pipe_request(pipe_name, "STATUS", resp, timeout_ms, error)) {
        return false;
    }
    return parse_status_response(resp, out, error);
}

bool ipc_set_config(const std::wstring &pipe_name, bool enabled, bool inject_input, bool enable_audio,
                    bool enable_clipboard, ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error,
                    uint32_t local_hold_ms)
{
    char req[192];
    std::snprintf(req, sizeof(req), "SET_CONFIG enabled=%u inject=%u audio=%u clipboard=%u local_hold=%u",
                  enabled ? 1u : 0u, inject_input ? 1u : 0u, enable_audio ? 1u : 0u, enable_clipboard ? 1u : 0u,
                  local_hold_ms <= 60000u ? local_hold_ms : 0u);
    std::string resp;
    if (!send_pipe_request(pipe_name, req, resp, timeout_ms, error)) {
        return false;
    }
    return parse_status_response(resp, out, error);
}

bool ipc_set_server(const std::wstring &pipe_name, std::string_view server_address, std::string_view server_key,
                    ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error)
{
    const std::string req = "SET_CONFIG server=" + escape_ipc_value(server_address)
        + " server_key=" + escape_ipc_value(server_key);
    std::string resp;
    if (!send_pipe_request(pipe_name, req, resp, timeout_ms, error)) {
        return false;
    }
    return parse_status_response(resp, out, error);
}

bool ipc_set_identity(const std::wstring &pipe_name, std::string_view device_id, std::string_view access_code,
                      ServiceStatusSnapshot &out, uint32_t timeout_ms, std::string &error)
{
    std::string req = "SET_IDENTITY";
    if (!device_id.empty()) {
        req += " id=" + escape_ipc_value(device_id);
    }
    if (!access_code.empty()) {
        req += " code=" + escape_ipc_value(access_code);
    }
    std::string resp;
    if (!send_pipe_request(pipe_name, req, resp, timeout_ms, error)) {
        return false;
    }
    return parse_status_response(resp, out, error);
}

bool ipc_disconnect_client(const std::wstring &pipe_name, uint32_t timeout_ms, std::string &error)
{
    std::string resp;
    if (!send_pipe_request(pipe_name, "DISCONNECT", resp, timeout_ms, error)) {
        return false;
    }
    if (resp.rfind("OK", 0) == 0) {
        return true;
    }
    error = resp;
    return false;
}

bool ipc_prepare_enrollment(const std::wstring &pipe_name, std::string_view username, uint64_t timestamp_ms,
                            ServiceEnrollmentPrep &out, uint32_t timeout_ms, std::string &error)
{
    out = {};
    const std::string req =
        "PREPARE_ENROLL username=" + escape_ipc_value(username) + " ts_ms=" + std::to_string(timestamp_ms);
    std::string resp;
    if (!send_pipe_request(pipe_name, req, resp, timeout_ms, error)) {
        return false;
    }
    if (resp.rfind("ERR", 0) == 0) {
        const size_t rpos = resp.find("reason=");
        error = (rpos != std::string::npos) ? unescape_ipc_value(std::string_view(resp).substr(rpos + 7)) : resp;
        return false;
    }
    if (resp.rfind("OK ", 0) != 0) {
        error = "malformed PREPARE_ENROLL response";
        return false;
    }
    size_t pos = 3;
    while (pos < resp.size()) {
        while (pos < resp.size() && resp[pos] == ' ') {
            ++pos;
        }
        size_t end = resp.find(' ', pos);
        if (end == std::string::npos) {
            end = resp.size();
        }
        const std::string_view tok(resp.data() + pos, end - pos);
        pos = end;
        const size_t eq = tok.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view k = tok.substr(0, eq);
        const std::string v = unescape_ipc_value(tok.substr(eq + 1));
        if (k == "device_id") {
            out.device_id = v;
        } else if (k == "cert_fp") {
            out.cert_fingerprint = v;
        } else if (k == "owner_secret") {
            out.owner_secret = v;
        } else if (k == "pubkey_hex") {
            out.pubkey_p256_hex = v;
        } else if (k == "sig_hex") {
            out.enrollment_sig_hex = v;
        }
    }
    if (out.device_id.empty() || out.cert_fingerprint.empty() || out.owner_secret.empty()
        || out.pubkey_p256_hex.empty() || out.enrollment_sig_hex.empty()) {
        error = "incomplete PREPARE_ENROLL fields";
        return false;
    }
    return true;
}

ServicePipeServer::~ServicePipeServer()
{
    stop();
}

bool ServicePipeServer::start(std::wstring pipe_name, Handler handler, bool restricted_dacl, std::string &error)
{
    stop();
    if (pipe_name.empty() || !handler) {
        error = "invalid pipe server arguments";
        return false;
    }

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ev == nullptr) {
        error = "CreateEventW failed";
        return false;
    }
    pipe_name_ = std::move(pipe_name);
    handler_ = std::move(handler);
    restricted_dacl_ = restricted_dacl;
    stop_event_ = ev;
    stop_requested_.store(false, std::memory_order_release);

    std::promise<bool> ready_promise;
    std::future<bool> ready_future = ready_promise.get_future();
    std::string start_err;

    thread_ = std::thread([this, &ready_promise, &start_err] {
        // 先验证首条管线可以创建成功再汇报就绪，消除启动竞态。
        SECURITY_ATTRIBUTES sa{};
        PSECURITY_DESCRIPTOR sd = nullptr;
        SECURITY_ATTRIBUTES *sa_ptr = nullptr;
        if (restricted_dacl_) {
            // LocalSystem (SY) + Administrators (BA) 完全控制；本机交互登录用户 (IU) 可读写控制管道。
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)", SDDL_REVISION_1, &sd, nullptr)
                != FALSE) {
                sa.nLength = sizeof(sa);
                sa.lpSecurityDescriptor = sd;
                sa.bInheritHandle = FALSE;
                sa_ptr = &sa;
            }
        }

        HANDLE first_pipe = CreateNamedPipeW(
            pipe_name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4, 8192, 8192, 1000, sa_ptr);
        if (first_pipe == INVALID_HANDLE_VALUE && sa_ptr != nullptr) {
            // 非 SYSTEM/非管理员开发调试下，若限制型 DACL 创建失败则退回当前用户默认安全描述符。
            first_pipe = CreateNamedPipeW(
                pipe_name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                4, 8192, 8192, 1000, nullptr);
            sa_ptr = nullptr;
        }
        if (first_pipe == INVALID_HANDLE_VALUE) {
            start_err = "CreateNamedPipeW failed (err=" + std::to_string(GetLastError()) + ")";
            if (sd != nullptr) {
                LocalFree(sd);
            }
            ready_promise.set_value(false);
            return;
        }

        running_.store(true, std::memory_order_release);
        ready_promise.set_value(true);

        const HANDLE stop_ev = static_cast<HANDLE>(stop_event_);
        const HANDLE io_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE pipe = first_pipe;

        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = CreateNamedPipeW(
                    pipe_name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    4, 8192, 8192, 1000, sa_ptr);
                if (pipe == INVALID_HANDLE_VALUE) {
                    if (WaitForSingleObject(stop_ev, 200) == WAIT_OBJECT_0) {
                        break;
                    }
                    continue;
                }
            }

            ResetEvent(io_ev);
            OVERLAPPED ov{};
            ov.hEvent = io_ev;
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            if (connected == FALSE) {
                const DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = TRUE;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {stop_ev, io_ev};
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
                    }
                }
            }

            if (connected != FALSE && !stop_requested_.load(std::memory_order_acquire)) {
                std::string request;
                char buf[512];
                while (request.size() < kMaxIpcLineBytes) {
                    DWORD got = 0;
                    if (!overlapped_read_chunk(pipe, stop_ev, io_ev, buf, sizeof(buf), got, 1000)) {
                        break;
                    }
                    request.append(buf, got);
                    const size_t nl = request.find('\n');
                    if (nl != std::string::npos) {
                        request.resize(nl);
                        break;
                    }
                }
                while (!request.empty() && (request.back() == '\r' || request.back() == '\n')) {
                    request.pop_back();
                }

                if (!request.empty()) {
                    std::string reply = handler_(request);
                    if (reply.empty() || reply.back() != '\n') {
                        reply.push_back('\n');
                    }
                    overlapped_write_all(pipe, stop_ev, io_ev, reply.data(), reply.size(), 1000);
                    FlushFileBuffers(pipe);
                }
                DisconnectNamedPipe(pipe);
            } else {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
        }

        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
        if (io_ev != nullptr) {
            CloseHandle(io_ev);
        }
        if (sd != nullptr) {
            LocalFree(sd);
        }
        running_.store(false, std::memory_order_release);
    });

    if (!ready_future.get()) {
        if (thread_.joinable()) {
            thread_.join();
        }
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
        error = start_err;
        return false;
    }
    return true;
}

void ServicePipeServer::stop()
{
    stop_requested_.store(true, std::memory_order_release);
    if (stop_event_ != nullptr) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (stop_event_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    running_.store(false, std::memory_order_release);
}

void ServicePipeServer::thread_main() {}

} // namespace pf::svc
