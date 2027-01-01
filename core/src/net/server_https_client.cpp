#include "net/server_https_client.h"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <wincrypt.h>
#else
#  include <arpa/inet.h>
#  include <cerrno>
#  if defined(__ANDROID__)
#    include <dirent.h>
#  endif
#  include <fcntl.h>
#  include <netdb.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <unistd.h>
#endif

namespace pf::net {

namespace {

#if defined(_WIN32)
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;

void ensure_winsock_initialized()
{
    static const int kInit = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa);
    }();
    (void)kInit;
}

void close_socket(SocketHandle s)
{
    if (s != kInvalidSocket) {
        ::closesocket(s);
    }
}

bool set_nonblocking(SocketHandle s)
{
    u_long mode = 1;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}

bool socket_would_block()
{
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}

int poll_socket(SocketHandle s, bool want_read, bool want_write, int timeout_ms)
{
    WSAPOLLFD pfd{};
    pfd.fd = s;
    pfd.events = static_cast<SHORT>((want_read ? POLLRDNORM : 0) | (want_write ? POLLWRNORM : 0));
    return ::WSAPoll(&pfd, 1, timeout_ms);
}

void load_windows_root_certs(SSL_CTX *ctx)
{
    X509_STORE *store = SSL_CTX_get_cert_store(ctx);
    if (store == nullptr) {
        return;
    }
    HCERTSTORE hstore = ::CertOpenSystemStoreW(0, L"ROOT");
    if (hstore == nullptr) {
        return;
    }
    PCCERT_CONTEXT cert_ctx = nullptr;
    while ((cert_ctx = ::CertEnumCertificatesInStore(hstore, cert_ctx)) != nullptr) {
        const unsigned char *der = cert_ctx->pbCertEncoded;
        X509 *x509 = ::d2i_X509(nullptr, &der, static_cast<long>(cert_ctx->cbCertEncoded));
        if (x509 != nullptr) {
            ::X509_STORE_add_cert(store, x509);
            ::X509_free(x509);
        }
    }
    ::CertCloseStore(hstore, 0);
}
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;

void ensure_winsock_initialized() {}

void close_socket(SocketHandle s)
{
    if (s >= 0) {
        ::close(s);
    }
}

bool set_nonblocking(SocketHandle s)
{
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool socket_would_block()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}

int poll_socket(SocketHandle s, bool want_read, bool want_write, int timeout_ms)
{
    struct pollfd pfd {};
    pfd.fd = s;
    pfd.events = static_cast<short>((want_read ? POLLIN : 0) | (want_write ? POLLOUT : 0));
    int rc = 0;
    do {
        rc = ::poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

void load_posix_root_certs(SSL_CTX *ctx)
{
    ::SSL_CTX_set_default_verify_paths(ctx);
    static const char *const kBundleCandidates[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/ssl/cert.pem",
        "/etc/pki/tls/certs/ca-bundle.crt",
    };
    for (const char *bundle : kBundleCandidates) {
        if (::access(bundle, R_OK) == 0) {
            ::SSL_CTX_load_verify_locations(ctx, bundle, nullptr);
            break;
        }
    }
#if defined(__ANDROID__)
    X509_STORE *store = ::SSL_CTX_get_cert_store(ctx);
    static const char *const kAndroidCaDirs[] = {
        "/apex/com.android.conscrypt/cacerts",
        "/system/etc/security/cacerts",
    };
    for (const char *ca_dir : kAndroidCaDirs) {
        if (store == nullptr || ::access(ca_dir, R_OK) != 0) {
            continue;
        }
        DIR *dir = ::opendir(ca_dir);
        if (dir == nullptr) {
            continue;
        }
        bool loaded_any = false;
        while (struct dirent *ent = ::readdir(dir)) {
            if (ent->d_name[0] == '.') {
                continue;
            }
            std::string full_path(ca_dir);
            full_path.push_back('/');
            full_path.append(ent->d_name);
            BIO *bio = ::BIO_new_file(full_path.c_str(), "r");
            if (bio == nullptr) {
                continue;
            }
            X509 *cert = ::PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
            if (cert != nullptr) {
                ::X509_STORE_add_cert(store, cert);
                ::X509_free(cert);
                loaded_any = true;
            }
            ::BIO_free(bio);
        }
        ::closedir(dir);
        if (loaded_any) {
            break;
        }
    }
#endif
}
#endif

uint64_t steady_now_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

int remaining_ms(uint64_t deadline_ms)
{
    const uint64_t now = steady_now_ms();
    if (now >= deadline_ms) {
        return 0;
    }
    const uint64_t diff = deadline_ms - now;
    return diff > 60000ull ? 60000 : static_cast<int>(diff);
}

bool is_ip_literal(const std::string &host)
{
    unsigned char buf[16]{};
#if defined(_WIN32)
    return ::InetPtonA(AF_INET, host.c_str(), buf) == 1 || ::InetPtonA(AF_INET6, host.c_str(), buf) == 1;
#else
    return ::inet_pton(AF_INET, host.c_str(), buf) == 1 || ::inet_pton(AF_INET6, host.c_str(), buf) == 1;
#endif
}

bool has_header_ctl(std::string_view s)
{
    for (unsigned char c : s) {
        if (c == '\r' || c == '\n' || c == '\0') {
            return true;
        }
    }
    return false;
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

std::string trim_http_ws(std::string_view s)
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

SocketHandle connect_tcp_with_timeout(const std::string &host, uint16_t port, uint32_t timeout_ms,
                                      std::string &out_err_code, std::string &out_err)
{
    ensure_winsock_initialized();

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));

    struct addrinfo *res = nullptr;
    const int gai = ::getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (gai != 0 || res == nullptr) {
        out_err_code = "dns_resolve_failed";
        out_err = "无法解析服务器域名: " + host;
        return kInvalidSocket;
    }

    const uint64_t overall_deadline = steady_now_ms() + std::max<uint32_t>(timeout_ms, 500u);
    SocketHandle connected = kInvalidSocket;

    for (struct addrinfo *ai = res; ai != nullptr; ai = ai->ai_next) {
        const int rem = remaining_ms(overall_deadline);
        if (rem <= 0) {
            out_err_code = "connect_timeout";
            out_err = "连接服务器超时";
            break;
        }

        SocketHandle s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == kInvalidSocket) {
            continue;
        }
        if (!set_nonblocking(s)) {
            close_socket(s);
            continue;
        }

        const int rc = ::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
        if (rc == 0) {
            connected = s;
            break;
        }
        if (!socket_would_block()) {
            close_socket(s);
            continue;
        }

        const int prc = poll_socket(s, false, true, rem);
        if (prc <= 0) {
            close_socket(s);
            if (prc == 0) {
                out_err_code = "connect_timeout";
                out_err = "连接服务器超时";
            }
            continue;
        }

        int so_err = 0;
#if defined(_WIN32)
        int opt_len = sizeof(so_err);
        if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&so_err), &opt_len) != 0 || so_err != 0) {
            close_socket(s);
            continue;
        }
#else
        socklen_t opt_len = sizeof(so_err);
        if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &opt_len) != 0 || so_err != 0) {
            close_socket(s);
            continue;
        }
#endif
        connected = s;
        break;
    }

    ::freeaddrinfo(res);
    if (connected == kInvalidSocket && out_err_code.empty()) {
        out_err_code = "connect_refused";
        out_err = "无法连接到服务器 " + host;
    }
    return connected;
}

bool decode_chunked_body(std::string_view raw, size_t max_bytes, std::string &out)
{
    out.clear();
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t line_end = raw.find("\r\n", pos);
        if (line_end == std::string_view::npos) {
            return false;
        }
        std::string_view size_token = raw.substr(pos, line_end - pos);
        const size_t semi = size_token.find(';');
        if (semi != std::string_view::npos) {
            size_token = size_token.substr(0, semi);
        }
        if (size_token.empty() || size_token.size() > 12) {
            return false;
        }
        size_t chunk_len = 0;
        for (char c : size_token) {
            if (c == ' ' || c == '\t') {
                continue;
            }
            size_t nib = 0;
            if (c >= '0' && c <= '9') {
                nib = static_cast<size_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                nib = static_cast<size_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                nib = static_cast<size_t>(c - 'A' + 10);
            } else {
                return false;
            }
            chunk_len = (chunk_len << 4) | nib;
            if (chunk_len > max_bytes) {
                return false;
            }
        }
        pos = line_end + 2;
        if (chunk_len == 0) {
            return true;
        }
        if (out.size() + chunk_len > max_bytes || pos + chunk_len + 2 > raw.size()) {
            return false;
        }
        out.append(raw.data() + pos, chunk_len);
        pos += chunk_len;
        if (raw[pos] != '\r' || raw[pos + 1] != '\n') {
            return false;
        }
        pos += 2;
    }
    return false;
}

bool parse_http_response(const std::string &raw, size_t max_body_bytes, HttpsResponse &out)
{
    const size_t hdr_end = raw.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        out.error_code = "invalid_http_response";
        out.error = "服务器返回了不完整的 HTTP 响应";
        return false;
    }

    const std::string_view header_block(raw.data(), hdr_end);
    const size_t first_line_end = header_block.find("\r\n");
    const std::string_view status_line =
        first_line_end == std::string_view::npos ? header_block : header_block.substr(0, first_line_end);

    if (status_line.size() < 12 || status_line.substr(0, 5) != "HTTP/") {
        out.error_code = "invalid_http_response";
        out.error = "服务器返回的不是有效 HTTP 响应";
        return false;
    }
    const size_t sp1 = status_line.find(' ');
    if (sp1 == std::string_view::npos || sp1 + 4 > status_line.size()) {
        out.error_code = "invalid_http_response";
        out.error = "HTTP 状态行格式无效";
        return false;
    }
    int code = 0;
    for (size_t i = sp1 + 1; i < sp1 + 4; ++i) {
        if (status_line[i] < '0' || status_line[i] > '9') {
            out.error_code = "invalid_http_response";
            out.error = "HTTP 状态码无效";
            return false;
        }
        code = code * 10 + (status_line[i] - '0');
    }
    out.status_code = code;

    bool chunked = false;
    bool has_content_length = false;
    size_t content_length = 0;

    if (first_line_end != std::string_view::npos) {
        size_t pos = first_line_end + 2;
        while (pos < header_block.size()) {
            const size_t eol = header_block.find("\r\n", pos);
            const std::string_view line =
                eol == std::string_view::npos ? header_block.substr(pos) : header_block.substr(pos, eol - pos);
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string name = ascii_lower(trim_http_ws(line.substr(0, colon)));
                const std::string val = trim_http_ws(line.substr(colon + 1));
                if (name == "content-type") {
                    out.content_type = val;
                } else if (name == "transfer-encoding") {
                    if (ascii_lower(val).find("chunked") != std::string::npos) {
                        chunked = true;
                    }
                } else if (name == "content-length") {
                    char *end = nullptr;
                    const unsigned long long parsed = std::strtoull(val.c_str(), &end, 10);
                    if (end == val.c_str() || *end != '\0' || parsed > max_body_bytes) {
                        out.error_code = "response_too_large";
                        out.error = "服务器响应体超出大小限制";
                        return false;
                    }
                    has_content_length = true;
                    content_length = static_cast<size_t>(parsed);
                }
            }
            if (eol == std::string_view::npos) {
                break;
            }
            pos = eol + 2;
        }
    }

    const std::string_view raw_body(raw.data() + hdr_end + 4, raw.size() - (hdr_end + 4));
    if (chunked) {
        if (!decode_chunked_body(raw_body, max_body_bytes, out.body)) {
            out.error_code = "invalid_chunked_body";
            out.error = "解析分块响应体失败";
            return false;
        }
    } else if (has_content_length) {
        if (raw_body.size() < content_length) {
            out.error_code = "truncated_http_body";
            out.error = "服务器响应体被提前截断";
            return false;
        }
        out.body.assign(raw_body.data(), content_length);
    } else {
        if (raw_body.size() > max_body_bytes) {
            out.error_code = "response_too_large";
            out.error = "服务器响应体超出大小限制";
            return false;
        }
        out.body.assign(raw_body.data(), raw_body.size());
    }

    out.transport_ok = true;
    return true;
}

std::string build_raw_http_request(const HttpsRequestOptions &opts)
{
    const std::string req_path = (opts.path.empty() || opts.path[0] != '/') ? ("/" + opts.path) : opts.path;
    const bool is_ipv6_host = (opts.host.find(':') != std::string::npos && opts.host.front() != '[');
    const std::string host_only = is_ipv6_host ? ("[" + opts.host + "]") : opts.host;
    const bool is_default_port = (opts.use_tls && opts.port == 443) || (!opts.use_tls && opts.port == 80);
    const std::string host_hdr = is_default_port ? host_only : (host_only + ":" + std::to_string(opts.port));

    std::string raw_req;
    raw_req.reserve(256 + opts.body.size());
    raw_req.append(opts.method.empty() ? "GET" : opts.method);
    raw_req.push_back(' ');
    raw_req.append(req_path);
    raw_req.append(" HTTP/1.1\r\nHost: ");
    raw_req.append(host_hdr);
    raw_req.append("\r\nUser-Agent: PlayfastClient/1.0\r\nAccept: application/json\r\nConnection: close\r\n");
    if (!opts.bearer_token.empty()) {
        raw_req.append("Authorization: Bearer ");
        raw_req.append(opts.bearer_token);
        raw_req.append("\r\n");
    }
    if (!opts.body.empty() || opts.method == "POST" || opts.method == "PUT") {
        if (!opts.content_type.empty()) {
            raw_req.append("Content-Type: ");
            raw_req.append(opts.content_type);
            raw_req.append("\r\n");
        }
        raw_req.append("Content-Length: ");
        raw_req.append(std::to_string(opts.body.size()));
        raw_req.append("\r\n");
    }
    raw_req.append("\r\n");
    raw_req.append(opts.body);
    return raw_req;
}

bool update_expected_wire_total(const std::string &raw_resp, size_t max_response_bytes, size_t &header_end_pos,
                                bool &known_fixed_len, size_t &expected_wire_total)
{
    if (header_end_pos == std::string::npos) {
        header_end_pos = raw_resp.find("\r\n\r\n");
        if (header_end_pos != std::string::npos) {
            const std::string lower_hdrs = ascii_lower(std::string_view(raw_resp.data(), header_end_pos));
            const size_t cl_pos = lower_hdrs.find("\r\ncontent-length:");
            if (cl_pos != std::string::npos) {
                const size_t val_start = cl_pos + std::strlen("\r\ncontent-length:");
                const size_t line_end = lower_hdrs.find("\r\n", val_start);
                const std::string cl_str = trim_http_ws(
                    std::string_view(raw_resp.data() + val_start,
                                     (line_end == std::string::npos ? header_end_pos : line_end) - val_start));
                char *end = nullptr;
                const unsigned long long cl_val = std::strtoull(cl_str.c_str(), &end, 10);
                if (end != cl_str.c_str() && *end == '\0' && cl_val <= max_response_bytes) {
                    known_fixed_len = true;
                    expected_wire_total = header_end_pos + 4 + static_cast<size_t>(cl_val);
                }
            }
        }
    }
    return known_fixed_len && raw_resp.size() >= expected_wire_total;
}

} // namespace

std::string url_encode_component(std::string_view raw)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(raw.size() + 8);
    for (unsigned char c : raw) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

bool https_request(const HttpsRequestOptions &opts, HttpsResponse &out_resp)
{
    out_resp = {};

    if (opts.host.empty() || opts.port == 0 || has_header_ctl(opts.host) || has_header_ctl(opts.path)
        || has_header_ctl(opts.method) || has_header_ctl(opts.bearer_token) || has_header_ctl(opts.content_type)) {
        out_resp.error_code = "invalid_request_options";
        out_resp.error = "请求参数非法";
        return false;
    }

    const uint64_t total_deadline = steady_now_ms() + std::max<uint32_t>(opts.total_timeout_ms, 1000u);
    const uint32_t conn_timeout =
        std::min<uint32_t>(opts.connect_timeout_ms, std::max<uint32_t>(opts.total_timeout_ms, 1000u));

    SocketHandle sock =
        connect_tcp_with_timeout(opts.host, opts.port, conn_timeout, out_resp.error_code, out_resp.error);
    if (sock == kInvalidSocket) {
        return false;
    }

    const std::string raw_req = build_raw_http_request(opts);
    const size_t max_wire = opts.max_response_bytes + 32768u;

    if (!opts.use_tls) {
        size_t sent_total = 0;
        while (sent_total < raw_req.size()) {
            const int chunk = static_cast<int>(std::min<size_t>(raw_req.size() - sent_total, 65536u));
            const int n = ::send(sock, raw_req.data() + sent_total, chunk, 0);
            if (n > 0) {
                sent_total += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && socket_would_block()) {
                const int rem = remaining_ms(total_deadline);
                if (rem <= 0 || poll_socket(sock, false, true, rem) <= 0) {
                    close_socket(sock);
                    out_resp.error_code = "request_send_timeout";
                    out_resp.error = "发送请求超时";
                    return false;
                }
                continue;
            }
            close_socket(sock);
            out_resp.error_code = "tcp_write_failed";
            out_resp.error = "发送请求失败";
            return false;
        }

        std::string raw_resp;
        raw_resp.reserve(4096);
        size_t header_end_pos = std::string::npos;
        bool known_fixed_len = false;
        size_t expected_wire_total = 0;
        char rx_buf[16384];
        for (;;) {
            const int n = ::recv(sock, rx_buf, sizeof(rx_buf), 0);
            if (n > 0) {
                if (raw_resp.size() + static_cast<size_t>(n) > max_wire) {
                    close_socket(sock);
                    out_resp.error_code = "response_too_large";
                    out_resp.error = "服务器响应超出上限";
                    return false;
                }
                raw_resp.append(rx_buf, static_cast<size_t>(n));
                if (update_expected_wire_total(raw_resp, opts.max_response_bytes, header_end_pos, known_fixed_len,
                                               expected_wire_total)) {
                    break;
                }
                continue;
            }
            if (n == 0) {
                break;
            }
            if (socket_would_block()) {
                const int rem = remaining_ms(total_deadline);
                if (rem <= 0 || poll_socket(sock, true, false, rem) <= 0) {
                    close_socket(sock);
                    out_resp.error_code = "response_timeout";
                    out_resp.error = "等待服务器响应超时";
                    return false;
                }
                continue;
            }
            close_socket(sock);
            out_resp.error_code = "tcp_read_failed";
            out_resp.error = "读取服务器响应失败";
            return false;
        }
        close_socket(sock);
        return parse_http_response(raw_resp, opts.max_response_bytes, out_resp);
    }

    SSL_CTX *ctx = ::SSL_CTX_new(::TLS_client_method());
    if (ctx == nullptr) {
        close_socket(sock);
        out_resp.error_code = "ssl_ctx_failed";
        out_resp.error = "初始化 TLS 上下文失败";
        return false;
    }
    ::SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    ::SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
#if defined(_WIN32)
    load_windows_root_certs(ctx);
#else
    load_posix_root_certs(ctx);
#endif

    SSL *ssl = ::SSL_new(ctx);
    if (ssl == nullptr) {
        ::SSL_CTX_free(ctx);
        close_socket(sock);
        out_resp.error_code = "ssl_new_failed";
        out_resp.error = "创建 TLS 会话失败";
        return false;
    }

    const bool host_is_ip = is_ip_literal(opts.host);
    if (!host_is_ip) {
        ::SSL_set_tlsext_host_name(ssl, opts.host.c_str());
    }
    ::SSL_set_fd(ssl, static_cast<int>(sock));

    auto cleanup = [&]() {
        ::SSL_free(ssl);
        ::SSL_CTX_free(ctx);
        close_socket(sock);
    };

    for (;;) {
        ::ERR_clear_error();
        const int rc = ::SSL_connect(ssl);
        if (rc == 1) {
            break;
        }
        const int ssl_err = ::SSL_get_error(ssl, rc);
        if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
            cleanup();
            out_resp.error_code = "tls_handshake_failed";
            out_resp.error = "服务器 HTTPS 握手失败";
            return false;
        }
        const int rem = remaining_ms(total_deadline);
        if (rem <= 0 || poll_socket(sock, ssl_err == SSL_ERROR_WANT_READ, ssl_err == SSL_ERROR_WANT_WRITE, rem) <= 0) {
            cleanup();
            out_resp.error_code = "tls_handshake_timeout";
            out_resp.error = "服务器 HTTPS 握手超时";
            return false;
        }
    }

    X509 *peer_cert = ::SSL_get1_peer_certificate(ssl);
    if (peer_cert == nullptr) {
        cleanup();
        out_resp.error_code = "tls_no_peer_cert";
        out_resp.error = "服务器未提供有效的 HTTPS 证书";
        return false;
    }

    bool host_name_matched = false;
    if (host_is_ip) {
        host_name_matched = (::X509_check_ip_asc(peer_cert, opts.host.c_str(), 0) == 1);
    } else {
        host_name_matched =
            (::X509_check_host(peer_cert, opts.host.c_str(), opts.host.size(), X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS,
                               nullptr)
             == 1);
    }
    ::X509_free(peer_cert);

    out_resp.ca_verified = (::SSL_get_verify_result(ssl) == X509_V_OK) && host_name_matched;
    if (!out_resp.ca_verified) {
        ::SSL_shutdown(ssl);
        cleanup();
        out_resp.error_code = "tls_untrusted_certificate";
        out_resp.error = "服务器 HTTPS 证书无效或与域名不匹配";
        return false;
    }

    size_t sent_total = 0;
    while (sent_total < raw_req.size()) {
        ::ERR_clear_error();
        const int chunk = static_cast<int>(std::min<size_t>(raw_req.size() - sent_total, 65536u));
        const int n = ::SSL_write(ssl, raw_req.data() + sent_total, chunk);
        if (n > 0) {
            sent_total += static_cast<size_t>(n);
            continue;
        }
        const int ssl_err = ::SSL_get_error(ssl, n);
        if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
            cleanup();
            out_resp.error_code = "tls_write_failed";
            out_resp.error = "发送 HTTPS 请求失败";
            return false;
        }
        const int rem = remaining_ms(total_deadline);
        if (rem <= 0 || poll_socket(sock, ssl_err == SSL_ERROR_WANT_READ, ssl_err == SSL_ERROR_WANT_WRITE, rem) <= 0) {
            cleanup();
            out_resp.error_code = "request_send_timeout";
            out_resp.error = "发送 HTTPS 请求超时";
            return false;
        }
    }

    std::string raw_resp;
    raw_resp.reserve(4096);
    size_t header_end_pos = std::string::npos;
    bool known_fixed_len = false;
    size_t expected_wire_total = 0;

    char rx_buf[16384];
    for (;;) {
        ::ERR_clear_error();
        const int n = ::SSL_read(ssl, rx_buf, sizeof(rx_buf));
        if (n > 0) {
            if (raw_resp.size() + static_cast<size_t>(n) > max_wire) {
                cleanup();
                out_resp.error_code = "response_too_large";
                out_resp.error = "服务器响应超出上限";
                return false;
            }
            raw_resp.append(rx_buf, static_cast<size_t>(n));
            if (update_expected_wire_total(raw_resp, opts.max_response_bytes, header_end_pos, known_fixed_len,
                                           expected_wire_total)) {
                break;
            }
            continue;
        }

        const int ssl_err = ::SSL_get_error(ssl, n);
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            break;
        }
        if (ssl_err == SSL_ERROR_SYSCALL && ::ERR_peek_error() == 0 && !raw_resp.empty()) {
            break;
        }
        if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
            cleanup();
            out_resp.error_code = "tls_read_failed";
            out_resp.error = "读取服务器响应失败";
            return false;
        }
        const int rem = remaining_ms(total_deadline);
        if (rem <= 0 || poll_socket(sock, ssl_err == SSL_ERROR_WANT_READ, ssl_err == SSL_ERROR_WANT_WRITE, rem) <= 0) {
            cleanup();
            out_resp.error_code = "response_timeout";
            out_resp.error = "等待服务器响应超时";
            return false;
        }
    }

    ::SSL_shutdown(ssl);
    cleanup();
    return parse_http_response(raw_resp, opts.max_response_bytes, out_resp);
}

bool https_json_request(const HttpsRequestOptions &opts, pf::json::Value &out_json, HttpsResponse &out_raw)
{
    out_json = pf::json::Value{};
    if (!https_request(opts, out_raw)) {
        return false;
    }

    std::string parse_err;
    const bool parsed_ok = !out_raw.body.empty() && pf::json::parse(out_raw.body, out_json, &parse_err);

    if (out_raw.status_code >= 200 && out_raw.status_code < 300) {
        if (!parsed_ok) {
            out_raw.error_code = "invalid_json_response";
            out_raw.error = "服务器返回的 JSON 格式无效";
            return false;
        }
        return true;
    }

    if (parsed_ok && out_json.is_object()) {
        if (const auto *ec = out_json.find("error"); ec != nullptr && ec->is_string() && !ec->as_string().empty()) {
            out_raw.error_code = ec->as_string();
        }
        if (const auto *msg = out_json.find("message"); msg != nullptr && msg->is_string() && !msg->as_string().empty()) {
            out_raw.error = msg->as_string();
        }
    }
    if (out_raw.error_code.empty()) {
        out_raw.error_code = "http_" + std::to_string(out_raw.status_code);
    }
    if (out_raw.error.empty()) {
        out_raw.error = "请求失败 (HTTP " + std::to_string(out_raw.status_code) + ")";
    }
    return false;
}

} // namespace pf::net
