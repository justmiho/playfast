#include "smtp_mailer.h"
#include "net/wan_protocol.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>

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
#  include <fcntl.h>
#  include <netdb.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <unistd.h>
#endif

namespace pf::srv {

namespace {

#if defined(_WIN32)
using SmtpSock = SOCKET;
constexpr SmtpSock kBadSmtpSock = INVALID_SOCKET;

void ensure_wsa_smtp()
{
    static const int kInit = []() {
        WSADATA wsa{};
        return ::WSAStartup(MAKEWORD(2, 2), &wsa);
    }();
    (void)kInit;
}

void close_smtp_sock(SmtpSock s)
{
    if (s != kBadSmtpSock) {
        ::closesocket(s);
    }
}

bool set_smtp_nonblocking(SmtpSock s)
{
    u_long nb = 1;
    return ::ioctlsocket(s, FIONBIO, &nb) == 0;
}

bool smtp_would_block()
{
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}

int poll_smtp_sock(SmtpSock s, bool rd, bool wr, int timeout_ms)
{
    WSAPOLLFD pfd{};
    pfd.fd = s;
    pfd.events = static_cast<SHORT>((rd ? POLLRDNORM : 0) | (wr ? POLLWRNORM : 0));
    return ::WSAPoll(&pfd, 1, timeout_ms);
}

void load_root_ca_store(SSL_CTX *ctx)
{
    X509_STORE *store = ::SSL_CTX_get_cert_store(ctx);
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
using SmtpSock = int;
constexpr SmtpSock kBadSmtpSock = -1;

void ensure_wsa_smtp() {}

void close_smtp_sock(SmtpSock s)
{
    if (s >= 0) {
        ::close(s);
    }
}

bool set_smtp_nonblocking(SmtpSock s)
{
    const int flags = ::fcntl(s, F_GETFL, 0);
    return flags >= 0 && ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool smtp_would_block()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}

int poll_smtp_sock(SmtpSock s, bool rd, bool wr, int timeout_ms)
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

void load_root_ca_store(SSL_CTX *ctx)
{
    ::SSL_CTX_set_default_verify_paths(ctx);
    static const char *const kBundles[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/ssl/cert.pem",
        "/etc/pki/tls/certs/ca-bundle.crt",
    };
    for (const char *b : kBundles) {
        if (::access(b, R_OK) == 0) {
            ::SSL_CTX_load_verify_locations(ctx, b, nullptr);
            break;
        }
    }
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
    return now >= deadline ? 0 : static_cast<int>(std::min<uint64_t>(deadline - now, 20000ull));
}

bool has_crlf_or_nul(std::string_view s)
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

std::string normalize_smtp_password(std::string_view host, std::string_view raw_pw)
{
    size_t b = 0;
    while (b < raw_pw.size() && (raw_pw[b] == ' ' || raw_pw[b] == '\t')) {
        ++b;
    }
    size_t e = raw_pw.size();
    while (e > b && (raw_pw[e - 1] == ' ' || raw_pw[e - 1] == '\t')) {
        --e;
    }
    const std::string_view trimmed = raw_pw.substr(b, e - b);
    const std::string lh = ascii_lower(host);
    const bool is_gmail = (lh.find("gmail.com") != std::string::npos || lh.find("googlemail.com") != std::string::npos);
    if (!is_gmail) {
        return std::string(trimmed);
    }
    // Google 16 位应用专用密码页面显示为 "xxxx xxxx xxxx xxxx"，自动去除空格避免粘贴出错
    std::string stripped;
    stripped.reserve(trimmed.size());
    for (char c : trimmed) {
        if (c != ' ') {
            stripped.push_back(c);
        }
    }
    return stripped;
}

std::string base64_encode(const uint8_t *data, size_t len)
{
    if (len == 0) {
        return {};
    }
    std::string out(((len + 2) / 3) * 4, '\0');
    const int n = ::EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), data, static_cast<int>(len));
    if (n < 0) {
        return {};
    }
    out.resize(static_cast<size_t>(n));
    return out;
}

std::string base64_encode_str(std::string_view s)
{
    return base64_encode(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

std::string format_rfc2822_date()
{
    const std::time_t now = std::time(nullptr);
    std::tm gmt{};
#if defined(_WIN32)
    ::gmtime_s(&gmt, &now);
#else
    ::gmtime_r(&now, &gmt);
#endif
    static const char *const kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%s, %02d %s %04d %02d:%02d:%02d +0000",
                  kDays[std::clamp(gmt.tm_wday, 0, 6)], gmt.tm_mday, kMonths[std::clamp(gmt.tm_mon, 0, 11)],
                  gmt.tm_year + 1900, gmt.tm_hour, gmt.tm_min, gmt.tm_sec);
    return std::string(buf);
}

std::string make_message_id(std::string_view sender_email)
{
    uint8_t rnd[12]{};
    pf::net::random_bytes_csprng(rnd, sizeof(rnd));
    static constexpr char kHex[] = "0123456789abcdef";
    std::string id = "<pf-";
    for (uint8_t b : rnd) {
        id.push_back(kHex[b >> 4]);
        id.push_back(kHex[b & 0x0Fu]);
    }
    const size_t at = sender_email.find('@');
    id.append(at != std::string_view::npos ? sender_email.substr(at) : std::string_view("@playfast.local"));
    id.push_back('>');
    return id;
}

class SmtpSession {
public:
    ~SmtpSession() { close(); }

    void close()
    {
        if (ssl_ != nullptr) {
            ::SSL_shutdown(ssl_);
            ::SSL_free(ssl_);
            ssl_ = nullptr;
        }
        if (ctx_ != nullptr) {
            ::SSL_CTX_free(ctx_);
            ctx_ = nullptr;
        }
        close_smtp_sock(sock_);
        sock_ = kBadSmtpSock;
    }

    bool connect_tcp(const std::string &host, uint16_t port, uint64_t deadline, std::string &err)
    {
        ensure_wsa_smtp();
        struct addrinfo hints {};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        char port_s[16];
        std::snprintf(port_s, sizeof(port_s), "%u", static_cast<unsigned>(port));

        struct addrinfo *res = nullptr;
        if (::getaddrinfo(host.c_str(), port_s, &hints, &res) != 0 || res == nullptr) {
            err = "无法解析 SMTP 服务器域名: " + host;
            return false;
        }

        for (struct addrinfo *ai = res; ai != nullptr; ai = ai->ai_next) {
            const int r = rem_ms(deadline);
            if (r <= 0) {
                break;
            }
            SmtpSock s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (s == kBadSmtpSock || !set_smtp_nonblocking(s)) {
                close_smtp_sock(s);
                continue;
            }
            const int rc = ::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
            if (rc == 0) {
                sock_ = s;
                break;
            }
            if (!smtp_would_block() || poll_smtp_sock(s, false, true, r) <= 0) {
                close_smtp_sock(s);
                continue;
            }
            int so_err = 0;
#if defined(_WIN32)
            int olen = sizeof(so_err);
            if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&so_err), &olen) != 0 || so_err != 0) {
                close_smtp_sock(s);
                continue;
            }
#else
            socklen_t olen = sizeof(so_err);
            if (::getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &olen) != 0 || so_err != 0) {
                close_smtp_sock(s);
                continue;
            }
#endif
            sock_ = s;
            break;
        }
        ::freeaddrinfo(res);
        if (sock_ == kBadSmtpSock) {
            err = "连接 SMTP 服务器失败 (" + host + ":" + std::to_string(port) + ")";
            return false;
        }
        return true;
    }

    bool upgrade_tls(const std::string &host, uint64_t deadline, std::string &err)
    {
        ctx_ = ::SSL_CTX_new(::TLS_client_method());
        if (ctx_ == nullptr) {
            err = "初始化 SMTP TLS 上下文失败";
            return false;
        }
        ::SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION);
        ::SSL_CTX_set_verify(ctx_, SSL_VERIFY_NONE, nullptr);
        load_root_ca_store(ctx_);

        ssl_ = ::SSL_new(ctx_);
        if (ssl_ == nullptr) {
            err = "创建 SMTP TLS 会话失败";
            return false;
        }

        unsigned char ip_buf[16]{};
#if defined(_WIN32)
        const bool is_ip = ::InetPtonA(AF_INET, host.c_str(), ip_buf) == 1
            || ::InetPtonA(AF_INET6, host.c_str(), ip_buf) == 1;
#else
        const bool is_ip = ::inet_pton(AF_INET, host.c_str(), ip_buf) == 1
            || ::inet_pton(AF_INET6, host.c_str(), ip_buf) == 1;
#endif
        if (!is_ip) {
            ::SSL_set_tlsext_host_name(ssl_, host.c_str());
        }
        ::SSL_set_fd(ssl_, static_cast<int>(sock_));

        for (;;) {
            ::ERR_clear_error();
            const int rc = ::SSL_connect(ssl_);
            if (rc == 1) {
                break;
            }
            const int se = ::SSL_get_error(ssl_, rc);
            if (se != SSL_ERROR_WANT_READ && se != SSL_ERROR_WANT_WRITE) {
                err = "SMTP TLS 握手失败（请确认端口 465 选 SSL/TLS，端口 587 选 STARTTLS）";
                return false;
            }
            const int r = rem_ms(deadline);
            if (r <= 0 || poll_smtp_sock(sock_, se == SSL_ERROR_WANT_READ, se == SSL_ERROR_WANT_WRITE, r) <= 0) {
                err = "SMTP TLS 握手超时";
                return false;
            }
        }

        X509 *cert = ::SSL_get1_peer_certificate(ssl_);
        if (cert == nullptr) {
            err = "SMTP 服务器未提供 TLS 证书";
            return false;
        }
        const bool host_ok = is_ip
            ? (::X509_check_ip_asc(cert, host.c_str(), 0) == 1)
            : (::X509_check_host(cert, host.c_str(), host.size(), X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS, nullptr) == 1);
        ::X509_free(cert);
        if (::SSL_get_verify_result(ssl_) != X509_V_OK || !host_ok) {
            err = "SMTP 服务器证书校验未通过";
            return false;
        }
        rx_buf_.clear();
        return true;
    }

    bool write_all(std::string_view data, uint64_t deadline, std::string &err)
    {
        size_t sent = 0;
        while (sent < data.size()) {
            const int chunk = static_cast<int>(std::min<size_t>(data.size() - sent, 16384u));
            if (ssl_ != nullptr) {
                ::ERR_clear_error();
                const int n = ::SSL_write(ssl_, data.data() + sent, chunk);
                if (n > 0) {
                    sent += static_cast<size_t>(n);
                    continue;
                }
                const int se = ::SSL_get_error(ssl_, n);
                const int r = rem_ms(deadline);
                if ((se != SSL_ERROR_WANT_READ && se != SSL_ERROR_WANT_WRITE) || r <= 0
                    || poll_smtp_sock(sock_, se == SSL_ERROR_WANT_READ, se == SSL_ERROR_WANT_WRITE, r) <= 0) {
                    err = "写入 SMTP 数据失败或超时";
                    return false;
                }
            } else {
                const int n = ::send(sock_, data.data() + sent, chunk, 0);
                if (n > 0) {
                    sent += static_cast<size_t>(n);
                    continue;
                }
                const int r = rem_ms(deadline);
                if (!smtp_would_block() || r <= 0 || poll_smtp_sock(sock_, false, true, r) <= 0) {
                    err = "写入 SMTP 数据失败或超时";
                    return false;
                }
            }
        }
        return true;
    }

    bool read_response(uint64_t deadline, int &out_code, std::string &out_full_text, std::string &err)
    {
        out_code = 0;
        out_full_text.clear();
        for (;;) {
            const size_t eol = rx_buf_.find("\r\n");
            if (eol != std::string::npos) {
                const std::string line = rx_buf_.substr(0, eol);
                rx_buf_.erase(0, eol + 2);
                if (line.size() < 3 || line[0] < '0' || line[0] > '9' || line[1] < '0' || line[1] > '9'
                    || line[2] < '0' || line[2] > '9') {
                    err = "SMTP 响应格式异常";
                    return false;
                }
                const int code = (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0');
                if (!out_full_text.empty()) {
                    out_full_text.push_back('\n');
                }
                out_full_text.append(line);
                if (line.size() == 3 || line[3] == ' ') {
                    out_code = code;
                    return true;
                }
                continue;
            }

            if (rx_buf_.size() > 32768u) {
                err = "SMTP 响应行过长";
                return false;
            }
            char tmp[2048];
            if (ssl_ != nullptr) {
                ::ERR_clear_error();
                const int n = ::SSL_read(ssl_, tmp, sizeof(tmp));
                if (n > 0) {
                    rx_buf_.append(tmp, static_cast<size_t>(n));
                    continue;
                }
                const int se = ::SSL_get_error(ssl_, n);
                const int r = rem_ms(deadline);
                if ((se != SSL_ERROR_WANT_READ && se != SSL_ERROR_WANT_WRITE) || r <= 0
                    || poll_smtp_sock(sock_, se == SSL_ERROR_WANT_READ, se == SSL_ERROR_WANT_WRITE, r) <= 0) {
                    err = "读取 SMTP 响应失败或超时";
                    return false;
                }
            } else {
                const int n = ::recv(sock_, tmp, sizeof(tmp), 0);
                if (n > 0) {
                    rx_buf_.append(tmp, static_cast<size_t>(n));
                    continue;
                }
                if (n == 0) {
                    err = "SMTP 服务器提前断开了连接";
                    return false;
                }
                const int r = rem_ms(deadline);
                if (!smtp_would_block() || r <= 0 || poll_smtp_sock(sock_, true, false, r) <= 0) {
                    err = "读取 SMTP 响应超时";
                    return false;
                }
            }
        }
    }

    bool cmd_expect(std::string_view cmd_no_crlf, int expected_code, uint64_t deadline, std::string &out_resp,
                    std::string &err)
    {
        std::string wire(cmd_no_crlf);
        wire.append("\r\n");
        if (!write_all(wire, deadline, err)) {
            return false;
        }
        int code = 0;
        if (!read_response(deadline, code, out_resp, err)) {
            return false;
        }
        if (code != expected_code) {
            err = "SMTP 返回错误 (" + std::to_string(code) + ")";
            return false;
        }
        return true;
    }

private:
    SmtpSock sock_ = kBadSmtpSock;
    SSL_CTX *ctx_ = nullptr;
    SSL *ssl_ = nullptr;
    std::string rx_buf_;
};

bool send_smtp_mail_internal(const SmtpSettings &cfg, std::string_view recipient_email, std::string_view subject_utf8,
                             std::string_view body_utf8, std::string &out_error)
{
    out_error.clear();
    std::string clean_sender;
    std::string clean_rcpt;
    if (!pf::net::is_valid_account_email(cfg.sender_email, clean_sender)) {
        out_error = "发件邮箱格式无效";
        return false;
    }
    if (!pf::net::is_valid_account_email(recipient_email, clean_rcpt)) {
        out_error = "收件邮箱格式无效";
        return false;
    }
    if (cfg.host.empty() || cfg.port == 0 || has_crlf_or_nul(cfg.host) || has_crlf_or_nul(cfg.sender_name)
        || has_crlf_or_nul(cfg.username)) {
        out_error = "SMTP 配置包含无效参数";
        return false;
    }

    const std::string sec = ascii_lower(cfg.security);
    const bool allow_plain_loopback =
        (sec == "none" && (cfg.host == "127.0.0.1" || cfg.host == "::1" || ascii_lower(cfg.host) == "localhost"));
    if (sec != "smtps" && sec != "starttls" && !allow_plain_loopback) {
        out_error = "SMTP 加密模式无效（需为 smtps 或 starttls）";
        return false;
    }

    const std::string auth_user = cfg.username.empty() ? clean_sender : cfg.username;
    const std::string auth_pw = normalize_smtp_password(cfg.host, cfg.app_password);
    if (!allow_plain_loopback && auth_pw.empty()) {
        out_error = "尚未填写 SMTP 应用专用密码";
        return false;
    }

    const uint64_t deadline = steady_ms() + 14000ull;
    SmtpSession sess;
    if (!sess.connect_tcp(cfg.host, cfg.port, deadline, out_error)) {
        return false;
    }

    if (sec == "smtps") {
        if (!sess.upgrade_tls(cfg.host, deadline, out_error)) {
            return false;
        }
    }

    int code = 0;
    std::string resp;
    if (!sess.read_response(deadline, code, resp, out_error) || code != 220) {
        if (out_error.empty()) {
            out_error = "SMTP 服务未就绪 (" + std::to_string(code) + ")";
        }
        return false;
    }

    if (!sess.cmd_expect("EHLO playfast", 250, deadline, resp, out_error)) {
        return false;
    }

    if (sec == "starttls") {
        if (!sess.cmd_expect("STARTTLS", 220, deadline, resp, out_error)) {
            out_error = "SMTP 服务器不支持 STARTTLS (" + out_error + ")";
            return false;
        }
        if (!sess.upgrade_tls(cfg.host, deadline, out_error)) {
            return false;
        }
        if (!sess.cmd_expect("EHLO playfast", 250, deadline, resp, out_error)) {
            return false;
        }
    }

    if (!auth_pw.empty()) {
        std::string plain_blob;
        plain_blob.push_back('\0');
        plain_blob.append(auth_user);
        plain_blob.push_back('\0');
        plain_blob.append(auth_pw);
        const std::string b64_plain =
            base64_encode(reinterpret_cast<const uint8_t *>(plain_blob.data()), plain_blob.size());
        ::OPENSSL_cleanse(plain_blob.data(), plain_blob.size());

        std::string auth_cmd = "AUTH PLAIN " + b64_plain;
        int auth_code = 0;
        if (!sess.write_all(auth_cmd + "\r\n", deadline, out_error)
            || !sess.read_response(deadline, auth_code, resp, out_error)) {
            return false;
        }
        if (auth_code != 235) {
            // 回退尝试 AUTH LOGIN
            if (sess.cmd_expect("AUTH LOGIN", 334, deadline, resp, out_error)
                && sess.cmd_expect(base64_encode_str(auth_user), 334, deadline, resp, out_error)
                && sess.cmd_expect(base64_encode_str(auth_pw), 235, deadline, resp, out_error)) {
                auth_code = 235;
            }
        }
        if (auth_code != 235) {
            out_error = "SMTP 登录认证失败（若使用 Gmail，请确认已开启两步验证并填入 16 位「应用专用密码」）";
            return false;
        }
    }

    if (!sess.cmd_expect("MAIL FROM:<" + clean_sender + ">", 250, deadline, resp, out_error)) {
        return false;
    }
    if (!sess.cmd_expect("RCPT TO:<" + clean_rcpt + ">", 250, deadline, resp, out_error)) {
        out_error = "收件地址被邮件服务器拒绝";
        return false;
    }
    if (!sess.cmd_expect("DATA", 354, deadline, resp, out_error)) {
        return false;
    }

    const std::string disp_name = cfg.sender_name.empty() ? "Playfast" : cfg.sender_name;
    const std::string encoded_from_name = "=?UTF-8?B?" + base64_encode_str(disp_name) + "?=";
    const std::string encoded_subject = "=?UTF-8?B?" + base64_encode_str(subject_utf8) + "?=";

    std::string msg;
    msg.reserve(512 + body_utf8.size());
    msg.append("Date: ").append(format_rfc2822_date()).append("\r\n");
    msg.append("Message-ID: ").append(make_message_id(clean_sender)).append("\r\n");
    msg.append("From: ").append(encoded_from_name).append(" <").append(clean_sender).append(">\r\n");
    msg.append("To: <").append(clean_rcpt).append(">\r\n");
    msg.append("Subject: ").append(encoded_subject).append("\r\n");
    msg.append("MIME-Version: 1.0\r\n");
    msg.append("Content-Type: text/plain; charset=UTF-8\r\n");
    msg.append("Content-Transfer-Encoding: 8bit\r\n\r\n");

    // 按 RFC 5321 对行首 '.' 做 dot-stuffing 并规范化 CRLF
    bool at_line_start = true;
    for (size_t i = 0; i < body_utf8.size(); ++i) {
        const char c = body_utf8[i];
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            msg.append("\r\n");
            at_line_start = true;
            continue;
        }
        if (at_line_start && c == '.') {
            msg.push_back('.');
        }
        msg.push_back(c);
        at_line_start = false;
    }
    if (!at_line_start) {
        msg.append("\r\n");
    }
    msg.append(".\r\n");

    if (!sess.write_all(msg, deadline, out_error) || !sess.read_response(deadline, code, resp, out_error)
        || code != 250) {
        if (out_error.empty()) {
            out_error = "邮件投递被拒绝 (" + std::to_string(code) + ")";
        }
        return false;
    }

    std::string quit_err;
    sess.write_all("QUIT\r\n", deadline, quit_err);
    return true;
}

} // namespace

bool send_smtp_verification_code(const SmtpSettings &cfg, std::string_view recipient_email, std::string_view code6,
                                 std::string &out_error)
{
    const std::string subject = "Playfast 注册验证码：" + std::string(code6);
    const std::string body = "您好，\n\n"
                             "您的 Playfast 账号注册验证码为：\n\n"
                             "    "
        + std::string(code6)
        + "\n\n"
          "该验证码在 5 分钟内有效。如非本人操作，请忽略此邮件。\n";
    return send_smtp_mail_internal(cfg, recipient_email, subject, body, out_error);
}

bool send_smtp_test_email(const SmtpSettings &cfg, std::string_view recipient_email, std::string &out_error)
{
    const std::string subject = "Playfast 邮件服务配置测试成功";
    const std::string body = "您好，\n\n"
                             "这是一封来自 Playfast 服务器的 SMTP 连通性测试邮件。\n"
                             "收到此邮件说明您的发件邮箱与应用专用密码配置正常，现可安全开启注册邮箱验证码功能。\n";
    return send_smtp_mail_internal(cfg, recipient_email, subject, body, out_error);
}

} // namespace pf::srv
