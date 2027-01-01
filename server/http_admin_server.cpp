#include "http_admin_server.h"
#include "admin_ui_html.h"
#include "client/json_lite.h"
#include "smtp_mailer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <cerrno>
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace pf::srv {

namespace {

constexpr uint32_t kMaxConcurrentHttpClients = 64;
constexpr size_t kMaxHttpRequestBytes = 65536;
constexpr int kHttpIoTimeoutMs = 8000;

#if defined(_WIN32)
using NativeSock = SOCKET;
constexpr NativeSock kBadSock = INVALID_SOCKET;

void ensure_wsa()
{
    static const int kOnce = []() {
        WSADATA wsa{};
        return ::WSAStartup(MAKEWORD(2, 2), &wsa);
    }();
    (void)kOnce;
}

void close_native_sock(NativeSock s)
{
    if (s != kBadSock) {
        ::closesocket(s);
    }
}

bool set_sock_nonblocking(NativeSock s)
{
    u_long nb = 1;
    return ::ioctlsocket(s, FIONBIO, &nb) == 0;
}

bool sock_would_block()
{
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}

int poll_native_sock(NativeSock s, bool rd, bool wr, int timeout_ms)
{
    WSAPOLLFD pfd{};
    pfd.fd = s;
    pfd.events = static_cast<SHORT>((rd ? POLLRDNORM : 0) | (wr ? POLLWRNORM : 0));
    return ::WSAPoll(&pfd, 1, timeout_ms);
}
#else
using NativeSock = int;
constexpr NativeSock kBadSock = -1;

void ensure_wsa() {}

void close_native_sock(NativeSock s)
{
    if (s >= 0) {
        ::close(s);
    }
}

bool set_sock_nonblocking(NativeSock s)
{
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool sock_would_block()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}

int poll_native_sock(NativeSock s, bool rd, bool wr, int timeout_ms)
{
    struct pollfd pfd {};
    pfd.fd = s;
    pfd.events = static_cast<short>((rd ? POLLIN : 0) | (wr ? POLLOUT : 0));
    int rc = 0;
    do {
        rc = ::poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    return rc;
}
#endif

uint64_t steady_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

int rem_ms(uint64_t deadline)
{
    const uint64_t now = steady_ms();
    return now >= deadline ? 0 : static_cast<int>(std::min<uint64_t>(deadline - now, 30000ull));
}

std::string ascii_lower(std::string_view s)
{
    std::string out(s);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

std::string trim_ws(std::string_view s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) {
        --e;
    }
    return std::string(s.substr(b, e - b));
}

std::string url_decode(std::string_view raw)
{
    auto hex_nib = [](char c, int &out) {
        if (c >= '0' && c <= '9') {
            out = c - '0';
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            out = c - 'a' + 10;
            return true;
        }
        if (c >= 'A' && c <= 'F') {
            out = c - 'A' + 10;
            return true;
        }
        return false;
    };
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '+') {
            out.push_back(' ');
        } else if (raw[i] == '%' && i + 2 < raw.size()) {
            int hi = 0;
            int lo = 0;
            if (hex_nib(raw[i + 1], hi) && hex_nib(raw[i + 2], lo)) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(raw[i]);
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

std::unordered_map<std::string, std::string> parse_query_params(std::string_view query)
{
    std::unordered_map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string_view pair = (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq == std::string_view::npos) {
            if (!pair.empty()) {
                out[url_decode(pair)] = "";
            }
        } else {
            out[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
        }
        if (amp == std::string_view::npos) {
            break;
        }
        pos = amp + 1;
    }
    return out;
}

struct ParsedHttpRequest {
    std::string method;
    std::string path;
    std::unordered_map<std::string, std::string> query;
    std::string bearer_token;
    std::string forwarded_ip;
    std::string body;
};

bool read_and_parse_http_request(NativeSock sock, ParsedHttpRequest &out)
{
    const uint64_t deadline = steady_ms() + kHttpIoTimeoutMs;
    std::string raw;
    raw.reserve(2048);
    size_t hdr_end = std::string::npos;
    size_t expected_total = 0;

    char buf[8192];
    for (;;) {
        const int n = ::recv(sock, buf, sizeof(buf), 0);
        if (n > 0) {
            if (raw.size() + static_cast<size_t>(n) > kMaxHttpRequestBytes) {
                return false;
            }
            raw.append(buf, static_cast<size_t>(n));
            if (hdr_end == std::string::npos) {
                hdr_end = raw.find("\r\n\r\n");
                if (hdr_end != std::string::npos) {
                    expected_total = hdr_end + 4;
                    const std::string lower = ascii_lower(std::string_view(raw.data(), hdr_end));
                    const size_t cl_pos = lower.find("\r\ncontent-length:");
                    if (cl_pos != std::string::npos) {
                        const size_t vs = cl_pos + std::strlen("\r\ncontent-length:");
                        const size_t le = lower.find("\r\n", vs);
                        const std::string cl_s = trim_ws(
                            std::string_view(raw.data() + vs, (le == std::string::npos ? hdr_end : le) - vs));
                        char *end = nullptr;
                        const unsigned long cl_v = std::strtoul(cl_s.c_str(), &end, 10);
                        if (end == cl_s.c_str() || *end != '\0' || expected_total + cl_v > kMaxHttpRequestBytes) {
                            return false;
                        }
                        expected_total += static_cast<size_t>(cl_v);
                    }
                }
            }
            if (hdr_end != std::string::npos && raw.size() >= expected_total) {
                break;
            }
            continue;
        }
        if (n == 0) {
            return false;
        }
        if (!sock_would_block()) {
            return false;
        }
        const int r = rem_ms(deadline);
        if (r <= 0 || poll_native_sock(sock, true, false, r) <= 0) {
            return false;
        }
    }

    const std::string_view header_block(raw.data(), hdr_end);
    const size_t line1_end = header_block.find("\r\n");
    const std::string_view req_line =
        (line1_end == std::string_view::npos) ? header_block : header_block.substr(0, line1_end);

    const size_t sp1 = req_line.find(' ');
    if (sp1 == std::string_view::npos) {
        return false;
    }
    const size_t sp2 = req_line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) {
        return false;
    }
    out.method = std::string(req_line.substr(0, sp1));
    const std::string_view target = req_line.substr(sp1 + 1, sp2 - (sp1 + 1));
    const size_t qpos = target.find('?');
    if (qpos == std::string_view::npos) {
        out.path = std::string(target);
    } else {
        out.path = std::string(target.substr(0, qpos));
        out.query = parse_query_params(target.substr(qpos + 1));
    }

    if (line1_end != std::string_view::npos) {
        size_t pos = line1_end + 2;
        while (pos < header_block.size()) {
            const size_t eol = header_block.find("\r\n", pos);
            const std::string_view line =
                (eol == std::string_view::npos) ? header_block.substr(pos) : header_block.substr(pos, eol - pos);
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string hname = ascii_lower(trim_ws(line.substr(0, colon)));
                const std::string hval = trim_ws(line.substr(colon + 1));
                if (hname == "authorization") {
                    if (hval.size() > 7 && ascii_lower(std::string_view(hval.data(), 7)) == "bearer ") {
                        out.bearer_token = trim_ws(std::string_view(hval.data() + 7, hval.size() - 7));
                    }
                } else if (hname == "cf-connecting-ip" || hname == "x-real-ip") {
                    if (!hval.empty() && hval.size() <= 64) {
                        out.forwarded_ip = hval;
                    }
                } else if (hname == "x-forwarded-for" && out.forwarded_ip.empty()) {
                    const size_t comma = hval.find(',');
                    const std::string first_ip =
                        trim_ws(comma == std::string::npos ? std::string_view(hval) : std::string_view(hval).substr(0, comma));
                    if (!first_ip.empty() && first_ip.size() <= 64) {
                        out.forwarded_ip = first_ip;
                    }
                }
            }
            if (eol == std::string_view::npos) {
                break;
            }
            pos = eol + 2;
        }
    }

    const size_t body_len = expected_total - (hdr_end + 4);
    out.body.assign(raw.data() + hdr_end + 4, body_len);
    return true;
}

const char *status_reason(int code)
{
    switch (code) {
    case 200:
        return "OK";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 409:
        return "Conflict";
    case 429:
        return "Too Many Requests";
    case 502:
        return "Bad Gateway";
    default:
        return "Internal Server Error";
    }
}

void write_http_response(NativeSock sock, int status_code, std::string_view content_type,
                         std::string_view extra_headers, std::string_view body)
{
    std::string resp;
    resp.reserve(256 + body.size());
    resp.append("HTTP/1.1 ");
    resp.append(std::to_string(status_code));
    resp.push_back(' ');
    resp.append(status_reason(status_code));
    resp.append("\r\nContent-Type: ");
    resp.append(content_type);
    resp.append("\r\nContent-Length: ");
    resp.append(std::to_string(body.size()));
    resp.append("\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n");
    if (!extra_headers.empty()) {
        resp.append(extra_headers);
    }
    resp.append("\r\n");
    resp.append(body);

    const uint64_t deadline = steady_ms() + kHttpIoTimeoutMs;
    size_t sent = 0;
    while (sent < resp.size()) {
        const int chunk = static_cast<int>(std::min<size_t>(resp.size() - sent, 65536u));
        const int n = ::send(sock, resp.data() + sent, chunk, 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && sock_would_block()) {
            const int r = rem_ms(deadline);
            if (r <= 0 || poll_native_sock(sock, false, true, r) <= 0) {
                break;
            }
            continue;
        }
        break;
    }
}

void send_json(NativeSock sock, int status_code, const pf::json::Value &val)
{
    const std::string payload = pf::json::stringify(val, false);
    write_http_response(sock, status_code, "application/json; charset=utf-8", "", payload);
}

void send_json_error(NativeSock sock, int status_code, std::string_view err_code, std::string_view msg)
{
    pf::json::Object obj;
    obj["ok"] = false;
    obj["error"] = std::string(err_code);
    obj["message"] = std::string(msg);
    send_json(sock, status_code, pf::json::Value(std::move(obj)));
}

int map_err_code_to_status(std::string_view ec)
{
    if (ec == "rate_limited") {
        return 429;
    }
    if (ec == "unauthorized" || ec == "invalid_credentials" || ec == "invalid_old_password"
        || ec == "invalid_password") {
        return 401;
    }
    if (ec == "account_disabled" || ec == "forbidden" || ec == "registration_closed" || ec == "admin_protected") {
        return 403;
    }
    if (ec == "username_taken") {
        return 409;
    }
    if (ec == "device_not_found") {
        return 404;
    }
    if (ec == "smtp_send_failed") {
        return 502;
    }
    return 400;
}

pf::json::Object user_summary_to_json(const UserSummary &u)
{
    pf::json::Object obj;
    obj["user_id"] = static_cast<int64_t>(u.user_id);
    obj["username"] = u.username;
    obj["role"] = u.role;
    obj["enabled"] = u.enabled;
    obj["max_session_kbps"] = static_cast<int64_t>(u.max_session_kbps);
    obj["max_devices"] = static_cast<int64_t>(u.max_devices);
    obj["max_concurrent_sessions"] = static_cast<int64_t>(u.max_concurrent_sessions);
    obj["created_at_epoch_sec"] = static_cast<int64_t>(u.created_at_epoch_sec);
    obj["last_login_epoch_sec"] = static_cast<int64_t>(u.last_login_epoch_sec);
    obj["enrolled_device_count"] = static_cast<int64_t>(u.enrolled_device_count);
    obj["online_device_count"] = static_cast<int64_t>(u.online_device_count);
    return obj;
}

pf::json::Object device_view_to_json(const EnrolledDeviceView &d, bool include_seal)
{
    pf::json::Object obj;
    obj["device_id"] = d.device_id;
    obj["owner_user_id"] = static_cast<int64_t>(d.owner_user_id);
    obj["owner_username"] = d.owner_username;
    obj["host_name"] = d.host_name;
    obj["os_platform"] = d.os_platform;
    obj["cert_fp_hex"] = d.cert_fp_hex;
    if (include_seal) {
        obj["owner_e2ee_seal"] = d.owner_e2ee_seal;
    }
    obj["online"] = d.online;
    obj["busy"] = d.busy;
    obj["last_ip"] = d.last_ip;
    obj["enrolled_at_epoch_sec"] = static_cast<int64_t>(d.enrolled_at_epoch_sec);
    obj["last_seen_epoch_sec"] = static_cast<int64_t>(d.last_seen_epoch_sec);
    return obj;
}

pf::json::Object smtp_to_redacted_json(const SmtpSettings &s)
{
    pf::json::Object obj;
    obj["host"] = s.host;
    obj["port"] = static_cast<int64_t>(s.port);
    obj["security"] = s.security;
    obj["sender_email"] = s.sender_email;
    obj["sender_name"] = s.sender_name;
    obj["username"] = s.username;
    obj["has_password"] = !s.app_password.empty();
    obj["configured"] = s.is_configured();
    return obj;
}

std::string j_str(const pf::json::Value &obj, std::string_view key, std::string_view def = "")
{
    const auto *v = obj.find(key);
    return (v != nullptr && v->is_string()) ? v->as_string() : std::string(def);
}

uint64_t j_u64(const pf::json::Value &obj, std::string_view key, uint64_t def = 0)
{
    const auto *v = obj.find(key);
    if (v == nullptr || !v->is_number()) {
        return def;
    }
    const int64_t iv = v->as_int64(static_cast<int64_t>(def));
    return iv >= 0 ? static_cast<uint64_t>(iv) : def;
}

uint32_t j_u32(const pf::json::Value &obj, std::string_view key, uint32_t def = 0)
{
    const uint64_t v = j_u64(obj, key, def);
    return v > 0xFFFFFFFFull ? def : static_cast<uint32_t>(v);
}

bool j_bool(const pf::json::Value &obj, std::string_view key, bool def = false)
{
    const auto *v = obj.find(key);
    return (v != nullptr && v->is_bool()) ? v->as_bool(def) : def;
}

} // namespace

HttpAdminServer::~HttpAdminServer()
{
    stop();
}

bool HttpAdminServer::start(const HttpAdminServerConfig &cfg, AuthStore *auth_store, SignalingService *signaling,
                            StatsSnapshotFn stats_fn, std::string &error)
{
    stop();
    ensure_wsa();

    if (auth_store == nullptr) {
        error = "AuthStore must not be null";
        return false;
    }
    cfg_ = cfg;
    auth_store_ = auth_store;
    signaling_ = signaling;
    stats_fn_ = std::move(stats_fn);
    stop_.store(false, std::memory_order_release);

    NativeSock ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == kBadSock) {
        error = "failed to create HTTP TCP listen socket";
        return false;
    }

#if !defined(_WIN32)
    int reuse = 1;
    ::setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg_.port);
    const std::string bind_host = cfg_.bind_ip.empty() ? "127.0.0.1" : cfg_.bind_ip;
#if defined(_WIN32)
    if (::InetPtonA(AF_INET, bind_host.c_str(), &addr.sin_addr) != 1) {
        close_native_sock(ls);
        error = "invalid HTTP bind IPv4 address: " + bind_host;
        return false;
    }
#else
    if (::inet_pton(AF_INET, bind_host.c_str(), &addr.sin_addr) != 1) {
        close_native_sock(ls);
        error = "invalid HTTP bind IPv4 address: " + bind_host;
        return false;
    }
#endif

    if (::bind(ls, reinterpret_cast<const struct sockaddr *>(&addr), sizeof(addr)) != 0
        || ::listen(ls, 64) != 0 || !set_sock_nonblocking(ls)) {
        close_native_sock(ls);
        error = "failed to bind/listen HTTP TCP port " + bind_host + ":" + std::to_string(cfg_.port);
        return false;
    }

    struct sockaddr_in actual {};
#if defined(_WIN32)
    int alen = sizeof(actual);
#else
    socklen_t alen = sizeof(actual);
#endif
    if (::getsockname(ls, reinterpret_cast<struct sockaddr *>(&actual), &alen) == 0) {
        bound_port_.store(ntohs(actual.sin_port), std::memory_order_release);
    } else {
        bound_port_.store(cfg_.port, std::memory_order_release);
    }

    listen_sock_ = static_cast<intptr_t>(ls);
    accept_thread_ = std::thread([this]() { accept_loop(); });
    return true;
}

void HttpAdminServer::stop()
{
    stop_.store(true, std::memory_order_release);
    if (auth_store_ != nullptr) {
        auth_store_->begin_shutdown();
    }

    if (listen_sock_ != -1) {
        close_native_sock(static_cast<NativeSock>(listen_sock_));
        listen_sock_ = -1;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    {
        std::unique_lock<std::mutex> lock(workers_mu_);
        workers_cv_.wait(lock, [this]() { return active_workers_ == 0; });
    }

    bound_port_.store(0, std::memory_order_release);
}

void HttpAdminServer::accept_loop()
{
    const NativeSock ls = static_cast<NativeSock>(listen_sock_);
    while (!stop_.load(std::memory_order_acquire)) {
        const int prc = poll_native_sock(ls, true, false, 150);
        if (prc <= 0) {
            continue;
        }
        for (;;) {
            struct sockaddr_in caddr {};
#if defined(_WIN32)
            int clen = sizeof(caddr);
#else
            socklen_t clen = sizeof(caddr);
#endif
            NativeSock cs = ::accept(ls, reinterpret_cast<struct sockaddr *>(&caddr), &clen);
            if (cs == kBadSock) {
                break;
            }
            if (stop_.load(std::memory_order_acquire)) {
                close_native_sock(cs);
                break;
            }

            char ip_buf[64]{};
#if defined(_WIN32)
            ::InetNtopA(AF_INET, &caddr.sin_addr, ip_buf, sizeof(ip_buf));
#else
            ::inet_ntop(AF_INET, &caddr.sin_addr, ip_buf, sizeof(ip_buf));
#endif
            std::string peer_ip = ip_buf[0] != '\0' ? std::string(ip_buf) : std::string("unknown");

            bool spawned = false;
            {
                std::lock_guard<std::mutex> lock(workers_mu_);
                if (active_workers_ < kMaxConcurrentHttpClients && !stop_.load(std::memory_order_acquire)) {
                    ++active_workers_;
                    spawned = true;
                }
            }
            if (!spawned) {
                close_native_sock(cs);
                continue;
            }

            const intptr_t raw_cs = static_cast<intptr_t>(cs);
            std::thread([this, raw_cs, ip = std::move(peer_ip)]() mutable {
                handle_client_socket(raw_cs, std::move(ip));
                {
                    std::lock_guard<std::mutex> lock(workers_mu_);
                    --active_workers_;
                }
                workers_cv_.notify_all();
            }).detach();
        }
    }
}

void HttpAdminServer::handle_client_socket(intptr_t raw_sock, std::string peer_ip)
{
    const NativeSock sock = static_cast<NativeSock>(raw_sock);
    if (!set_sock_nonblocking(sock)) {
        close_native_sock(sock);
        return;
    }

    auto finish = [&]() { close_native_sock(sock); };

    ParsedHttpRequest req{};
    if (!read_and_parse_http_request(sock, req)) {
        finish();
        return;
    }

    // 仅当直接连接方为本机反代（127.0.0.1）时才采信反代传入的真实客户端 IP
    if (peer_ip == "127.0.0.1" && !req.forwarded_ip.empty()) {
        peer_ip = req.forwarded_ip;
    }

    const HttpServerLiveStats live = stats_fn_ ? stats_fn_() : HttpServerLiveStats{};
    const uint16_t http_port = bound_port();
    const uint16_t effective_udp_port = live.udp_port != 0 ? live.udp_port : pf::net::kDefaultServerPort;

    // 1. 统一网页门户首页
    if (req.method == "GET" && (req.path == "/" || req.path == "/admin" || req.path == "/index.html")) {
        write_http_response(
            sock, 200, "text/html; charset=utf-8",
            "X-Frame-Options: DENY\r\nContent-Security-Policy: default-src 'self'; script-src 'unsafe-inline'; "
            "style-src 'unsafe-inline'\r\n",
            std::string_view(kAdminConsoleHtml, sizeof(kAdminConsoleHtml) - 1));
        finish();
        return;
    }

    // 2. 公开探测接口（供客户端登录前获取注册策略、邮箱验证码开关与 UDP 信令端口）
    if (req.method == "GET" && req.path == "/api/v1/public/info") {
        const AuthPolicy pol = auth_store_->get_policy();
        pf::json::Object obj;
        obj["ok"] = true;
        obj["version"] = cfg_.server_version;
        obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
        obj["http_port"] = static_cast<int64_t>(http_port);
        obj["registration_mode"] = pol.registration_mode;
        obj["email_verification_enabled"] = pol.email_verification_enabled;
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    auto parse_body_obj = [&](pf::json::Value &out_body) -> bool {
        std::string perr;
        if (!pf::json::parse(req.body, out_body, &perr) || !out_body.is_object()) {
            send_json_error(sock, 400, "invalid_json", "请求体必须是合法 JSON 对象");
            return false;
        }
        return true;
    };

    // 3. 发送注册邮箱验证码
    if (req.method == "POST" && req.path == "/api/v1/auth/send-code") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        std::string canonical_email;
        std::string code6;
        SmtpSettings smtp{};
        uint32_t cooldown_sec = 60;
        std::string ec;
        std::string emsg;
        if (!auth_store_->prepare_email_verification_code(peer_ip, j_str(body, "email"), j_str(body, "invite_code"),
                                                          canonical_email, code6, smtp, cooldown_sec, ec, emsg)) {
            pf::json::Object err_obj;
            err_obj["ok"] = false;
            err_obj["error"] = ec;
            err_obj["message"] = emsg;
            err_obj["cooldown_sec"] = static_cast<int64_t>(cooldown_sec);
            send_json(sock, map_err_code_to_status(ec), pf::json::Value(std::move(err_obj)));
            finish();
            return;
        }

        std::string mail_err;
        if (!send_smtp_verification_code(smtp, canonical_email, code6, mail_err)) {
            auth_store_->rollback_email_verification_code(canonical_email);
            send_json_error(sock, 502, "smtp_send_failed",
                            mail_err.empty() ? "发送验证邮件失败，请稍后重试" : mail_err);
            finish();
            return;
        }

        pf::json::Object obj;
        obj["ok"] = true;
        obj["cooldown_sec"] = static_cast<int64_t>(60);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    // 4. 用户邮箱注册 / 登录
    if (req.method == "POST" && req.path == "/api/v1/auth/register") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        const std::string raw_acct = !j_str(body, "email").empty() ? j_str(body, "email") : j_str(body, "username");
        AuthSessionResult res{};
        std::string ec;
        std::string emsg;
        if (!auth_store_->register_user(peer_ip, raw_acct, j_str(body, "login_verifier_hex"),
                                        j_str(body, "invite_code"), j_str(body, "email_code"), res, ec, emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        obj["user_id"] = static_cast<int64_t>(res.user_id);
        obj["username"] = res.username;
        obj["role"] = res.role;
        obj["session_token"] = res.session_token;
        obj["signal_token"] = res.signal_token;
        obj["expires_at_epoch_sec"] = static_cast<int64_t>(res.expires_at_epoch_sec);
        obj["effective_max_kbps"] = static_cast<int64_t>(res.effective_max_kbps);
        obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "POST" && req.path == "/api/v1/auth/login") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        const std::string raw_acct = !j_str(body, "email").empty() ? j_str(body, "email") : j_str(body, "username");
        AuthSessionResult res{};
        std::string ec;
        std::string emsg;
        if (!auth_store_->login_user(peer_ip, raw_acct, j_str(body, "login_verifier_hex"), res, ec, emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        obj["user_id"] = static_cast<int64_t>(res.user_id);
        obj["username"] = res.username;
        obj["role"] = res.role;
        obj["session_token"] = res.session_token;
        obj["signal_token"] = res.signal_token;
        obj["expires_at_epoch_sec"] = static_cast<int64_t>(res.expires_at_epoch_sec);
        obj["effective_max_kbps"] = static_cast<int64_t>(res.effective_max_kbps);
        obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    // ---- 以下接口均需要 Bearer 登录态 ----
    UserSummary authed_user{};
    std::string authed_signal_token;
    if (req.bearer_token.empty()
        || !auth_store_->authenticate_bearer(req.bearer_token, authed_user, authed_signal_token)) {
        send_json_error(sock, 401, "unauthorized", "登录会话已过期或无效，请重新登录");
        finish();
        return;
    }

    if (req.method == "GET" && req.path == "/api/v1/auth/me") {
        pf::json::Object obj;
        obj["ok"] = true;
        obj["user"] = user_summary_to_json(authed_user);
        obj["signal_token"] = authed_signal_token;
        obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "POST" && req.path == "/api/v1/auth/logout") {
        auth_store_->logout_bearer(req.bearer_token);
        pf::json::Object obj;
        obj["ok"] = true;
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "POST" && req.path == "/api/v1/auth/change-password") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        std::unordered_map<std::string, std::string> re_sealed;
        if (const auto *rs = body.find("re_sealed_devices"); rs != nullptr && rs->is_object()) {
            for (const auto &kv : rs->as_object()) {
                if (kv.second.is_string()) {
                    re_sealed[kv.first] = kv.second.as_string();
                }
            }
        }
        std::string ec;
        std::string emsg;
        if (!auth_store_->change_own_password(authed_user.user_id, j_str(body, "old_login_verifier_hex"),
                                              j_str(body, "new_login_verifier_hex"), re_sealed, req.bearer_token, ec,
                                              emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "POST" && req.path == "/api/v1/auth/delete-account") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        std::string ec;
        std::string emsg;
        if (!auth_store_->delete_own_account(authed_user.user_id, j_str(body, "login_verifier_hex"), ec, emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    // 5. 被控设备绑定、同账号实时设备长轮询、解绑
    if (req.method == "POST" && req.path == "/api/v1/devices/enroll") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        HostEnrollRequest ereq{};
        ereq.device_id = j_str(body, "device_id");
        ereq.host_name = j_str(body, "host_name");
        ereq.os_platform = j_str(body, "os_platform");
        ereq.pubkey_p256_hex = j_str(body, "pubkey_p256_hex");
        ereq.cert_fp_hex = j_str(body, "cert_fp_hex");
        ereq.timestamp_ms = j_u64(body, "timestamp_ms", 0);
        ereq.enrollment_sig_hex = j_str(body, "enrollment_sig_hex");
        ereq.owner_e2ee_seal = j_str(body, "owner_e2ee_seal");

        HostEnrollResult eres{};
        std::string ec;
        std::string emsg;
        if (!auth_store_->enroll_host_device(authed_user.user_id, ereq, eres, ec, emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        obj["assigned_device_id"] = eres.assigned_device_id;
        obj["id_reassigned"] = eres.id_reassigned;
        obj["device_signal_token"] = eres.device_signal_token;
        obj["devices_revision"] = static_cast<int64_t>(eres.devices_revision);
        obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "GET" && req.path == "/api/v1/devices/mine") {
        uint64_t since_rev = 0;
        uint32_t wait_ms = 0;
        if (auto it = req.query.find("since_rev"); it != req.query.end()) {
            since_rev = static_cast<uint64_t>(std::strtoull(it->second.c_str(), nullptr, 10));
        }
        if (auto it = req.query.find("wait_ms"); it != req.query.end()) {
            wait_ms = static_cast<uint32_t>(std::strtoul(it->second.c_str(), nullptr, 10));
        }

        uint64_t cur_rev = 0;
        std::vector<EnrolledDeviceView> devs;
        auth_store_->wait_user_devices_snapshot(authed_user.user_id, since_rev, wait_ms, cur_rev, devs);

        pf::json::Array arr;
        arr.reserve(devs.size());
        for (const auto &d : devs) {
            arr.emplace_back(device_view_to_json(d, true));
        }
        pf::json::Object obj;
        obj["ok"] = true;
        obj["revision"] = static_cast<int64_t>(cur_rev);
        obj["devices"] = std::move(arr);
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    if (req.method == "POST" && req.path == "/api/v1/devices/unbind") {
        pf::json::Value body;
        if (!parse_body_obj(body)) {
            finish();
            return;
        }
        std::string ec;
        std::string emsg;
        if (!auth_store_->unbind_device(authed_user.user_id, authed_user.role == "admin", j_str(body, "device_id"), ec,
                                        emsg)) {
            send_json_error(sock, map_err_code_to_status(ec), ec, emsg);
            finish();
            return;
        }
        pf::json::Object obj;
        obj["ok"] = true;
        send_json(sock, 200, pf::json::Value(std::move(obj)));
        finish();
        return;
    }

    // ---- 6. 管理后台专属接口（必须 role == "admin"）----
    if (req.path.rfind("/api/v1/admin/", 0) == 0) {
        if (authed_user.role != "admin") {
            send_json_error(sock, 403, "admin_required", "需要管理员权限");
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/overview") {
            const AuthPolicy pol = auth_store_->get_policy();
            const SmtpSettings smtp = auth_store_->get_smtp_settings();
            pf::json::Object pol_obj;
            pol_obj["registration_mode"] = pol.registration_mode;
            pol_obj["email_verification_enabled"] = pol.email_verification_enabled;
            pol_obj["default_max_session_kbps"] = static_cast<int64_t>(pol.default_max_session_kbps);
            pol_obj["default_max_devices_per_user"] = static_cast<int64_t>(pol.default_max_devices_per_user);
            pol_obj["default_max_concurrent_sessions"] = static_cast<int64_t>(pol.default_max_concurrent_sessions);

            pf::json::Object obj;
            obj["ok"] = true;
            obj["version"] = cfg_.server_version;
            obj["admin_username"] = authed_user.username;
            obj["udp_port"] = static_cast<int64_t>(effective_udp_port);
            obj["http_port"] = static_cast<int64_t>(http_port);
            obj["io_backend"] = live.io_backend;
            obj["hosts_online"] = static_cast<int64_t>(live.hosts_online);
            obj["relay_slots_active"] = static_cast<int64_t>(live.relay_slots_active);
            obj["connect_grants"] = static_cast<int64_t>(live.connect_grants);
            obj["relay_packets_forwarded"] = static_cast<int64_t>(live.relay_packets_forwarded);
            obj["relay_bytes_forwarded"] = static_cast<int64_t>(live.relay_bytes_forwarded);
            obj["policy"] = std::move(pol_obj);
            obj["smtp"] = smtp_to_redacted_json(smtp);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/policy") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            AuthPolicy pol = auth_store_->get_policy();
            if (body.find("registration_mode") != nullptr) {
                pol.registration_mode = j_str(body, "registration_mode", pol.registration_mode);
            }
            if (body.find("email_verification_enabled") != nullptr) {
                pol.email_verification_enabled =
                    j_bool(body, "email_verification_enabled", pol.email_verification_enabled);
            }
            if (body.find("default_max_session_kbps") != nullptr) {
                pol.default_max_session_kbps = j_u32(body, "default_max_session_kbps", pol.default_max_session_kbps);
            }
            if (body.find("default_max_devices_per_user") != nullptr) {
                pol.default_max_devices_per_user =
                    j_u32(body, "default_max_devices_per_user", pol.default_max_devices_per_user);
            }
            if (body.find("default_max_concurrent_sessions") != nullptr) {
                pol.default_max_concurrent_sessions =
                    j_u32(body, "default_max_concurrent_sessions", pol.default_max_concurrent_sessions);
            }
            std::string err;
            if (!auth_store_->update_policy(pol, err)) {
                send_json_error(sock, 400, "invalid_policy", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/smtp") {
            pf::json::Object obj;
            obj["ok"] = true;
            obj["smtp"] = smtp_to_redacted_json(auth_store_->get_smtp_settings());
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/smtp") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            SmtpSettings s = auth_store_->get_smtp_settings();
            if (body.find("host") != nullptr) {
                s.host = trim_ws(j_str(body, "host", s.host));
            }
            if (body.find("port") != nullptr) {
                s.port = static_cast<uint16_t>(std::clamp<uint32_t>(j_u32(body, "port", s.port), 1u, 65535u));
            }
            if (body.find("security") != nullptr) {
                s.security = trim_ws(j_str(body, "security", s.security));
            }
            if (body.find("sender_email") != nullptr) {
                s.sender_email = trim_ws(j_str(body, "sender_email"));
            }
            if (body.find("sender_name") != nullptr) {
                s.sender_name = trim_ws(j_str(body, "sender_name", "Playfast"));
            }
            if (body.find("username") != nullptr) {
                s.username = trim_ws(j_str(body, "username"));
            }
            const bool has_pw_field = (body.find("app_password") != nullptr);
            const std::string new_pw = j_str(body, "app_password");
            const bool keep_existing = !has_pw_field || (new_pw.empty() && j_bool(body, "keep_existing_password", true));
            if (!keep_existing || !new_pw.empty()) {
                s.app_password = new_pw;
            }

            std::string err;
            if (!auth_store_->update_smtp_settings(s, keep_existing, err)) {
                send_json_error(sock, 400, "invalid_smtp", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["smtp"] = smtp_to_redacted_json(auth_store_->get_smtp_settings());
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/smtp/test") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            SmtpSettings s = auth_store_->get_smtp_settings();
            if (!j_str(body, "host").empty()) {
                s.host = trim_ws(j_str(body, "host"));
            }
            if (body.find("port") != nullptr) {
                s.port = static_cast<uint16_t>(std::clamp<uint32_t>(j_u32(body, "port", s.port), 1u, 65535u));
            }
            if (!j_str(body, "security").empty()) {
                s.security = trim_ws(j_str(body, "security"));
            }
            if (!j_str(body, "sender_email").empty()) {
                s.sender_email = trim_ws(j_str(body, "sender_email"));
            }
            if (!j_str(body, "sender_name").empty()) {
                s.sender_name = trim_ws(j_str(body, "sender_name"));
            }
            if (body.find("username") != nullptr) {
                s.username = trim_ws(j_str(body, "username"));
            }
            if (!j_str(body, "app_password").empty()) {
                s.app_password = j_str(body, "app_password");
            }
            const std::string rcpt =
                !j_str(body, "recipient_email").empty() ? trim_ws(j_str(body, "recipient_email")) : s.sender_email;
            std::string mail_err;
            if (!send_smtp_test_email(s, rcpt, mail_err)) {
                send_json_error(sock, 502, "smtp_send_failed", mail_err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/invites") {
            const auto invs = auth_store_->list_invites();
            pf::json::Array arr;
            arr.reserve(invs.size());
            for (const auto &it : invs) {
                pf::json::Object o;
                o["code"] = it.code;
                o["max_uses"] = static_cast<int64_t>(it.max_uses);
                o["used_count"] = static_cast<int64_t>(it.used_count);
                o["expires_at_epoch_sec"] = static_cast<int64_t>(it.expires_at_epoch_sec);
                o["created_at_epoch_sec"] = static_cast<int64_t>(it.created_at_epoch_sec);
                o["created_by"] = it.created_by;
                o["note"] = it.note;
                o["revoked"] = it.revoked;
                arr.emplace_back(std::move(o));
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["invites"] = std::move(arr);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/invites") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            std::vector<InviteRecord> created;
            std::string err;
            if (!auth_store_->create_invites(authed_user.username, j_u32(body, "count", 1),
                                             j_u32(body, "max_uses", 1), j_u64(body, "valid_seconds", 604800),
                                             j_str(body, "note"), created, err)) {
                send_json_error(sock, 400, "invite_create_failed", err);
                finish();
                return;
            }
            pf::json::Array arr;
            for (const auto &it : created) {
                pf::json::Object o;
                o["code"] = it.code;
                o["max_uses"] = static_cast<int64_t>(it.max_uses);
                o["expires_at_epoch_sec"] = static_cast<int64_t>(it.expires_at_epoch_sec);
                o["note"] = it.note;
                arr.emplace_back(std::move(o));
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["created"] = std::move(arr);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/invites/revoke") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            std::string err;
            if (!auth_store_->revoke_invite(j_str(body, "code"), err)) {
                send_json_error(sock, 404, "invite_not_found", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/invites/delete") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            std::string err;
            if (!auth_store_->delete_invite(j_str(body, "code"), err)) {
                send_json_error(sock, 404, "invite_not_found", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/users") {
            const auto users = auth_store_->list_users();
            pf::json::Array arr;
            arr.reserve(users.size());
            for (const auto &u : users) {
                arr.emplace_back(user_summary_to_json(u));
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["users"] = std::move(arr);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/users") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            UserSummary created{};
            std::string gen_pw;
            std::string err;
            const std::string raw_acct = !j_str(body, "email").empty() ? j_str(body, "email") : j_str(body, "username");
            if (!auth_store_->admin_create_user(raw_acct, j_str(body, "password"),
                                                j_str(body, "login_verifier_hex"), j_str(body, "role", "user"),
                                                j_u32(body, "max_session_kbps", 0), j_u32(body, "max_devices", 0),
                                                created, gen_pw, err)) {
                send_json_error(sock, 400, "user_create_failed", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["user"] = user_summary_to_json(created);
            if (!gen_pw.empty()) {
                obj["generated_password"] = gen_pw;
            }
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/users/update") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            const uint64_t target_uid = j_u64(body, "user_id", 0);
            bool en_val = false;
            const bool *en_ptr = nullptr;
            if (const auto *ev = body.find("enabled"); ev != nullptr && ev->is_bool()) {
                en_val = ev->as_bool();
                en_ptr = &en_val;
            }
            std::string role_val;
            const std::string *role_ptr = nullptr;
            if (const auto *rv = body.find("role"); rv != nullptr && rv->is_string()) {
                role_val = rv->as_string();
                role_ptr = &role_val;
            }
            uint32_t kbps_val = 0;
            const uint32_t *kbps_ptr = nullptr;
            if (body.find("max_session_kbps") != nullptr) {
                kbps_val = j_u32(body, "max_session_kbps", 0);
                kbps_ptr = &kbps_val;
            }
            uint32_t devs_val = 0;
            const uint32_t *devs_ptr = nullptr;
            if (body.find("max_devices") != nullptr) {
                devs_val = j_u32(body, "max_devices", 16);
                devs_ptr = &devs_val;
            }
            uint32_t sess_val = 0;
            const uint32_t *sess_ptr = nullptr;
            if (body.find("max_concurrent_sessions") != nullptr) {
                sess_val = j_u32(body, "max_concurrent_sessions", 4);
                sess_ptr = &sess_val;
            }
            std::string pw_val;
            const std::string *pw_ptr = nullptr;
            if (const auto *pv = body.find("reset_password");
                pv != nullptr && pv->is_string() && !pv->as_string().empty()) {
                pw_val = pv->as_string();
                pw_ptr = &pw_val;
            }

            std::string err;
            if (!auth_store_->admin_update_user(target_uid, authed_user.user_id, en_ptr, role_ptr, kbps_ptr, devs_ptr,
                                                sess_ptr, pw_ptr, err)) {
                send_json_error(sock, 400, "user_update_failed", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/users/delete") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            const uint64_t target_uid = j_u64(body, "user_id", 0);
            std::string err;
            if (!auth_store_->admin_delete_user(target_uid, authed_user.user_id, err)) {
                send_json_error(sock, 400, "user_delete_failed", err);
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/devices") {
            const auto devs = auth_store_->list_all_devices();
            pf::json::Array arr;
            arr.reserve(devs.size());
            for (const auto &d : devs) {
                arr.emplace_back(device_view_to_json(d, false));
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["devices"] = std::move(arr);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "GET" && req.path == "/api/v1/admin/sessions") {
            pf::json::Array arr;
            if (signaling_ != nullptr) {
                const auto grants = signaling_->snapshot_active_grants();
                arr.reserve(grants.size());
                for (const auto &g : grants) {
                    pf::json::Object o;
                    o["offer_id"] = static_cast<int64_t>(g.offer_id);
                    o["controller_user_id"] = static_cast<int64_t>(g.controller_user_id);
                    o["controller_username"] = g.controller_username;
                    o["client_endpoint"] = g.client_endpoint;
                    o["host_device_id"] = g.host_device_id;
                    o["host_owner_user_id"] = static_cast<int64_t>(g.host_owner_user_id);
                    o["host_owner_username"] = g.host_owner_username;
                    o["worker_index"] = static_cast<int64_t>(g.worker_index);
                    o["max_kbps"] = static_cast<int64_t>(g.max_kbps);
                    o["force_relay"] = g.force_relay;
                    o["created_epoch_sec"] = static_cast<int64_t>(g.created_epoch_sec);
                    arr.emplace_back(std::move(o));
                }
            }
            pf::json::Object obj;
            obj["ok"] = true;
            obj["sessions"] = std::move(arr);
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }

        if (req.method == "POST" && req.path == "/api/v1/admin/sessions/kick") {
            pf::json::Value body;
            if (!parse_body_obj(body)) {
                finish();
                return;
            }
            const uint64_t offer_id = j_u64(body, "offer_id", 0);
            const bool kicked = (signaling_ != nullptr && offer_id != 0 && signaling_->kick_relay_grant(offer_id));
            if (!kicked) {
                send_json_error(sock, 404, "session_not_found", "未找到该中继会话或已结束");
                finish();
                return;
            }
            pf::json::Object obj;
            obj["ok"] = true;
            send_json(sock, 200, pf::json::Value(std::move(obj)));
            finish();
            return;
        }
    }

    send_json_error(sock, 404, "not_found", "未知的 API 路径");
    finish();
}

} // namespace pf::srv
