// 干净网关纯 HTTP 反代后端、邮箱注册 + 可选 Gmail/SMTP 6 位邮箱验证码、
// 同账号实时上线监听+免配对一键 E2EE 控制、同服不同号控制码+配对码隔离、
// 以及服务器管理后台（策略/SMTP配置/邀请码/限速/禁用/强踢）全链路自动化测试。

#include "playfast/core.h"

#include "client/json_lite.h"
#include "net/identity.h"
#include "net/nat_traversal.h"
#include "net/quic_control.h"
#include "net/server_account_client.h"
#include "net/server_https_client.h"
#include "net/udp_socket.h"
#include "net/wan_protocol.h"
#include "server_instance.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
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
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                                       \
            ++g_failures;                                                                                              \
        }                                                                                                              \
    } while (0)

uint64_t steady_now_ns()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

int64_t steady_now_us()
{
    return static_cast<int64_t>(steady_now_ns() / 1000ull);
}

uint64_t epoch_now_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string bytes_to_hex(const uint8_t *data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

struct MiniRemoteHost {
    pf::net::HostIdentity identity{};
    pf::net::UdpSocket sock{};
    pf::net::HostSignalingAgent sig{};
    pf::net::QuicControlHost quic{};
    std::atomic<bool> stop{false};
    std::atomic<bool> peer_authed{false};
    std::atomic<uint32_t> clipboard_rx{0};
    std::string last_clipboard;
    std::thread worker;

    bool start(const std::string &data_dir, const std::string &server_addr, const std::string &device_pfc_token,
               std::string &err)
    {
        if (!pf::net::load_or_create_host_identity(data_dir, identity, err)) {
            return false;
        }
        if (!sock.open("127.0.0.1", 0, err)) {
            return false;
        }
        if (!sig.init(server_addr, device_pfc_token, sock.port(), identity, true, nullptr, err)) {
            return false;
        }

        pf::net::QuicHostConfig qcfg{};
        qcfg.local = sock.local_endpoint();
        qcfg.identity = identity;
        qcfg.host_name = "Alice-Workstation";
        qcfg.host_platform = "windows";
        qcfg.host_codec_mask = pf::net::kCodecBitH264;
        qcfg.default_bitrate_kbps = 15000;

        pf::net::QuicHostCallbacks cbs{};
        cbs.peer_current = [this](const pf::net::Endpoint &ep) { return sig.is_active_logical_peer(ep); };
        cbs.on_authenticated = [this](const pf::net::AuthenticatedPeer &) {
            peer_authed.store(true, std::memory_order_release);
        };
        cbs.on_disconnected = [this](const std::string &) {
            peer_authed.store(false, std::memory_order_release);
            sig.clear_active_offer();
        };
        cbs.on_clipboard = [this](const pf::net::ClipboardMsg &m) {
            last_clipboard = m.text;
            clipboard_rx.fetch_add(1, std::memory_order_release);
        };
        if (!quic.start(qcfg, std::move(cbs), err)) {
            return false;
        }

        worker = std::thread([this]() {
            auto send_fn = [this](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                const pf::net::PeerRoute r = sig.route().for_host_peer(to);
                if (r.mode != PF_CONN_NONE) {
                    r.send(sock, d, n);
                } else {
                    sock.send_to(to, d, n);
                }
            };

            uint8_t buf[2048];
            while (!stop.load(std::memory_order_acquire)) {
                const uint64_t now_ns = steady_now_ns();
                const int64_t now_us = static_cast<int64_t>(now_ns / 1000ull);
                const bool busy = quic.has_active_client();
                sig.tick(now_us, busy, sock);
                quic.tick(now_ns, send_fn);

                pf::net::Endpoint from{};
                const int n = sock.receive(buf, sizeof(buf), 5, &from);
                if (n > 0) {
                    pf::net::Endpoint logical{};
                    const uint8_t *inner = nullptr;
                    size_t inner_len = 0;
                    const auto act = sig.on_datagram(from, buf, static_cast<size_t>(n), now_us, quic.has_active_client(),
                                                     sock, logical, inner, inner_len);
                    if (act == pf::net::HostSignalingAgent::InboundAction::deliver_inner
                        && pf::net::is_quic_packet(inner, inner_len)) {
                        quic.on_packet(logical, inner, inner_len, steady_now_ns(), send_fn);
                    }
                }
            }
            quic.shutdown(steady_now_ns(), send_fn);
        });
        return true;
    }

    void shutdown()
    {
        stop.store(true, std::memory_order_release);
        if (worker.joinable()) {
            worker.join();
        }
        sock.close();
    }
};

struct DialOutcome {
    bool wan_ready = false;
    bool quic_authenticated = false;
    bool auth_rejected = false;
    uint32_t observed_relay_max_kbps = 0;
    pf::net::MediaSessionKeys media_keys{};
};

DialOutcome run_controller_dial(const std::string &server_addr, const std::string &controller_pfc_token,
                                const std::string &target_device_id, const std::string &secret_or_code,
                                bool force_relay, const std::string &clipboard_probe, uint32_t timeout_ms,
                                bool keep_alive_briefly = false)
{
    DialOutcome out{};
    pf::net::UdpSocket sock{};
    std::string err;
    if (!sock.open("127.0.0.1", 0, err)) {
        return out;
    }

    pf::net::ClientWanConnector wan{};
    if (!wan.init(server_addr, controller_pfc_token, target_device_id, sock.port(), force_relay, err)) {
        return out;
    }

    pf::net::QuicControlClient qclient{};
    bool quic_started = false;

    auto send_quic = [&](const pf::net::Endpoint &, const uint8_t *d, size_t n) {
        wan.route().send(sock, d, n);
    };

    const int64_t start_us = steady_now_us();
    const int64_t deadline_us = start_us + static_cast<int64_t>(timeout_ms) * 1000;
    wan.start_attempt(start_us, sock);

    uint8_t buf[2048];
    while (steady_now_us() < deadline_us) {
        const uint64_t now_ns = steady_now_ns();
        const int64_t now_us = static_cast<int64_t>(now_ns / 1000ull);
        wan.tick(now_us, sock);

        if (wan.failed()) {
            break;
        }
        if (wan.ready() && !quic_started) {
            out.wan_ready = true;
            pf::net::QuicClientConfig cc{};
            cc.local = sock.local_endpoint();
            cc.remote = wan.logical_peer();
            cc.access_code = secret_or_code;
            cc.expected_device_id = target_device_id;
            cc.expected_cert_fingerprint = wan.resolved_host_cert_fingerprint();
            cc.client_codec_mask = pf::net::kCodecBitH264;
            cc.media_client_id = 0x12345678u;
            cc.handshake_timeout_ms = timeout_ms;
            if (!qclient.start(cc, now_ns, send_quic, err)) {
                break;
            }
            quic_started = true;
        }
        if (quic_started) {
            qclient.tick(now_ns, send_quic);
            if (qclient.state() == pf::net::QuicControlClient::State::authenticated) {
                wan.mark_authenticated();
                out.quic_authenticated = true;
                out.observed_relay_max_kbps = wan.relay_max_kbps();
                out.media_keys = qclient.session_info().media_keys;
                if (!clipboard_probe.empty()) {
                    pf::net::ClipboardMsg cm{};
                    cm.text = clipboard_probe;
                    qclient.send_clipboard(cm, steady_now_ns(), send_quic);
                    // 短暂驱动发出控制流帧
                    for (int k = 0; k < 8; ++k) {
                        pf::net::Endpoint f{};
                        const int rn = sock.receive(buf, sizeof(buf), 10, &f);
                        if (rn > 0) {
                            const uint8_t *in = nullptr;
                            size_t in_len = 0;
                            if (wan.on_datagram(f, buf, static_cast<size_t>(rn), steady_now_us(), sock, in, in_len)
                                    == pf::net::ClientWanConnector::InboundAction::deliver_inner
                                && pf::net::is_quic_packet(in, in_len)) {
                                qclient.on_packet(wan.logical_peer(), in, in_len, steady_now_ns(), send_quic);
                            }
                        }
                        qclient.tick(steady_now_ns(), send_quic);
                    }
                }
                if (!keep_alive_briefly) {
                    qclient.close(steady_now_ns(), send_quic);
                }
                break;
            }
            if (qclient.state() == pf::net::QuicControlClient::State::failed) {
                out.auth_rejected = qclient.auth_rejected();
                break;
            }
        }

        pf::net::Endpoint from{};
        const int n = sock.receive(buf, sizeof(buf), 5, &from);
        if (n > 0) {
            const uint8_t *inner = nullptr;
            size_t inner_len = 0;
            const auto act = wan.on_datagram(from, buf, static_cast<size_t>(n), steady_now_us(), sock, inner, inner_len);
            if (act == pf::net::ClientWanConnector::InboundAction::deliver_inner && quic_started
                && pf::net::is_quic_packet(inner, inner_len)) {
                qclient.on_packet(wan.logical_peer(), inner, inner_len, steady_now_ns(), send_quic);
            }
        }
    }

    out.observed_relay_max_kbps = wan.relay_max_kbps();
    sock.close();
    return out;
}

class MockLoopbackSmtpServer {
public:
    ~MockLoopbackSmtpServer() { stop(); }

    bool start()
    {
#if defined(_WIN32)
        WSADATA wsa{};
        ::WSAStartup(MAKEWORD(2, 2), &wsa);
        listen_sock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == INVALID_SOCKET) {
            return false;
        }
#else
        listen_sock_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_sock_ < 0) {
            return false;
        }
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listen_sock_, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            close_sock(listen_sock_);
            listen_sock_ = kBadSock;
            return false;
        }
#if defined(_WIN32)
        int alen = sizeof(addr);
#else
        socklen_t alen = sizeof(addr);
#endif
        if (::getsockname(listen_sock_, reinterpret_cast<sockaddr *>(&addr), &alen) != 0) {
            close_sock(listen_sock_);
            listen_sock_ = kBadSock;
            return false;
        }
        port_ = ntohs(addr.sin_port);
        if (::listen(listen_sock_, 8) != 0) {
            close_sock(listen_sock_);
            listen_sock_ = kBadSock;
            return false;
        }
        running_.store(true, std::memory_order_release);
        worker_ = std::thread([this]() { accept_loop(); });
        return port_ != 0;
    }

    void stop()
    {
        running_.store(false, std::memory_order_release);
        if (listen_sock_ != kBadSock) {
            close_sock(listen_sock_);
            listen_sock_ = kBadSock;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    uint16_t port() const { return port_; }

    uint32_t delivered_count() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return delivered_;
    }

    std::string last_verification_code() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return last_code6_;
    }

    std::string last_rcpt() const
    {
        std::lock_guard<std::mutex> lk(mu_);
        return last_rcpt_;
    }

private:
#if defined(_WIN32)
    using SockT = SOCKET;
    static constexpr SockT kBadSock = INVALID_SOCKET;
    static void close_sock(SockT s)
    {
        if (s != INVALID_SOCKET) {
            ::closesocket(s);
        }
    }
#else
    using SockT = int;
    static constexpr SockT kBadSock = -1;
    static void close_sock(SockT s)
    {
        if (s >= 0) {
            ::close(s);
        }
    }
#endif

    static bool send_str(SockT s, const char *txt)
    {
        const size_t n = std::strlen(txt);
        size_t off = 0;
        while (off < n) {
            const int w = ::send(s, txt + off, static_cast<int>(n - off), 0);
            if (w <= 0) {
                return false;
            }
            off += static_cast<size_t>(w);
        }
        return true;
    }

    static std::string extract_code6_from_body(const std::string &data)
    {
        const size_t hdr_end = data.find("\r\n\r\n");
        const size_t start = (hdr_end != std::string::npos) ? (hdr_end + 4) : 0;
        for (size_t i = start; i + 6 <= data.size(); ++i) {
            bool all_digits = true;
            for (size_t k = 0; k < 6; ++k) {
                if (!std::isdigit(static_cast<unsigned char>(data[i + k]))) {
                    all_digits = false;
                    break;
                }
            }
            if (!all_digits) {
                continue;
            }
            const bool prev_digit = (i > start) && std::isdigit(static_cast<unsigned char>(data[i - 1]));
            const bool next_digit = (i + 6 < data.size()) && std::isdigit(static_cast<unsigned char>(data[i + 6]));
            if (!prev_digit && !next_digit) {
                return data.substr(i, 6);
            }
        }
        return {};
    }

    void handle_client(SockT cs)
    {
        send_str(cs, "220 localhost ESMTP MockPlayfast\r\n");
        std::string buf;
        bool in_data = false;
        std::string data_buf;
        std::string cur_rcpt;
        char chunk[1024];
        while (running_.load(std::memory_order_acquire)) {
            const int r = ::recv(cs, chunk, sizeof(chunk), 0);
            if (r <= 0) {
                break;
            }
            if (!in_data) {
                buf.append(chunk, static_cast<size_t>(r));
                while (true) {
                    const size_t eol = buf.find("\r\n");
                    if (eol == std::string::npos) {
                        break;
                    }
                    const std::string line = buf.substr(0, eol);
                    buf.erase(0, eol + 2);
                    if (line.rfind("EHLO", 0) == 0 || line.rfind("HELO", 0) == 0) {
                        send_str(cs, "250-localhost\r\n250 AUTH PLAIN LOGIN\r\n");
                    } else if (line.rfind("AUTH PLAIN", 0) == 0) {
                        send_str(cs, "235 2.7.0 Authentication successful\r\n");
                    } else if (line.rfind("MAIL FROM:", 0) == 0) {
                        send_str(cs, "250 2.1.0 OK\r\n");
                    } else if (line.rfind("RCPT TO:", 0) == 0) {
                        cur_rcpt = line;
                        send_str(cs, "250 2.1.5 OK\r\n");
                    } else if (line == "DATA") {
                        send_str(cs, "354 End data with <CR><LF>.<CR><LF>\r\n");
                        in_data = true;
                        data_buf = buf;
                        buf.clear();
                        break;
                    } else if (line == "QUIT") {
                        send_str(cs, "221 2.0.0 Bye\r\n");
                        close_sock(cs);
                        return;
                    } else {
                        send_str(cs, "250 OK\r\n");
                    }
                }
            } else {
                data_buf.append(chunk, static_cast<size_t>(r));
            }
            if (in_data) {
                const size_t end_dot = data_buf.find("\r\n.\r\n");
                if (end_dot != std::string::npos) {
                    const std::string payload = data_buf.substr(0, end_dot);
                    buf = data_buf.substr(end_dot + 5);
                    data_buf.clear();
                    in_data = false;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        ++delivered_;
                        last_rcpt_ = cur_rcpt;
                        const std::string c6 = extract_code6_from_body(payload);
                        if (!c6.empty()) {
                            last_code6_ = c6;
                        }
                    }
                    send_str(cs, "250 2.0.0 Queued\r\n");
                }
            }
        }
        close_sock(cs);
    }

    void accept_loop()
    {
        while (running_.load(std::memory_order_acquire)) {
            sockaddr_in cli{};
#if defined(_WIN32)
            int clen = sizeof(cli);
#else
            socklen_t clen = sizeof(cli);
#endif
            SockT cs = ::accept(listen_sock_, reinterpret_cast<sockaddr *>(&cli), &clen);
            if (cs == kBadSock) {
                break;
            }
            handle_client(cs);
        }
    }

    SockT listen_sock_ = kBadSock;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread worker_;
    mutable std::mutex mu_;
    uint32_t delivered_ = 0;
    std::string last_code6_;
    std::string last_rcpt_;
};

} // namespace

int main()
{
    std::error_code ec;
    const auto tmp_root = std::filesystem::temp_directory_path(ec)
        / ("pf_srv_auth_admin_test_" + std::to_string(epoch_now_ms()));
    const auto srv_dir = tmp_root / "srv";
    const auto host_dir = tmp_root / "host_alice";
    std::filesystem::create_directories(srv_dir, ec);
    std::filesystem::create_directories(host_dir, ec);

    // 1. 启动干净架构 playfast-server（UDP 信令/中继 + 纯 HTTP 反代门户/API）
    pf::srv::ServerConfig scfg{};
    scfg.bind_ip = "127.0.0.1";
    scfg.port = 0;
    scfg.http_bind_ip = "127.0.0.1";
    scfg.http_port = 0;
    scfg.max_session_kbps = 18000;
    scfg.data_dir = srv_dir.string();
    scfg.suppress_startup_banner = true;

    pf::srv::PlayfastServer server;
    std::string err;
    CHECK(server.start(scfg, err));
    const uint16_t udp_port = server.port();
    const uint16_t http_port = server.http_port();
    const std::string udp_addr = "127.0.0.1:" + std::to_string(udp_port);
    const std::string http_url = "http://127.0.0.1:" + std::to_string(http_port);
    const std::string admin_pw = server.bootstrap_admin().plaintext_password;

    CHECK(udp_port != 0 && http_port != 0);
    CHECK(server.bootstrap_admin().created_or_reset && admin_pw.size() >= 12);
    std::printf("[auth_test] server started: udp=%u http=%u\n", static_cast<unsigned>(udp_port),
                static_cast<unsigned>(http_port));

    // 2. 验证纯 HTTP 反代网关 API 与内嵌极简 Web 门户单页应用
    {
        pf::net::HttpsRequestOptions opt{};
        opt.use_tls = false;
        opt.host = "127.0.0.1";
        opt.port = http_port;
        opt.method = "GET";
        opt.path = "/api/v1/public/info";

        pf::json::Value info_json;
        pf::net::HttpsResponse raw{};
        CHECK(pf::net::https_json_request(opt, info_json, raw));
        CHECK(info_json.find("registration_mode")->as_string() == "invite_only");
        CHECK(!info_json.find("email_verification_enabled")->as_bool());
        CHECK(info_json.find("udp_port")->as_int64() == udp_port);

        opt.path = "/";
        pf::net::HttpsResponse html_resp{};
        CHECK(pf::net::https_request(opt, html_resp) && html_resp.status_code == 200);
        CHECK(html_resp.body.find("<title>Playfast</title>") != std::string::npos);
        CHECK(html_resp.body.find("注册账号") != std::string::npos);
        CHECK(html_resp.body.find("复制邀请码") != std::string::npos);
        CHECK(html_resp.body.find("复制链接") == std::string::npos);
        CHECK(html_resp.body.find("注销账号") != std::string::npos);
        CHECK(html_resp.body.find("smtp.gmail.com") != std::string::npos);
        CHECK(html_resp.body.find("reSealDeviceSecret") != std::string::npos);

        const auto pub_probe = pf::net::server_account_probe_public_info(http_url);
        CHECK(pub_probe.ok && !pub_probe.use_tls);
        CHECK(pub_probe.registration_mode == "invite_only");
        CHECK(!pub_probe.email_verification_enabled);
        std::printf("[auth_test] Clean HTTP gateway + Web Portal HTML + public info probe: OK\n");
    }

    auto api_post = [&](const std::string &path, const std::string &bearer, const pf::json::Object &body_obj,
                        pf::json::Value &out_json, pf::net::HttpsResponse &out_raw) -> bool {
        pf::net::HttpsRequestOptions opt{};
        opt.use_tls = false;
        opt.host = "127.0.0.1";
        opt.port = http_port;
        opt.method = "POST";
        opt.path = path;
        opt.bearer_token = bearer;
        opt.body = pf::json::stringify(pf::json::Value(body_obj), false);
        return pf::net::https_json_request(opt, out_json, out_raw);
    };

    auto api_get = [&](const std::string &path, const std::string &bearer, uint32_t timeout_ms,
                       pf::json::Value &out_json, pf::net::HttpsResponse &out_raw) -> bool {
        pf::net::HttpsRequestOptions opt{};
        opt.use_tls = false;
        opt.host = "127.0.0.1";
        opt.port = http_port;
        opt.method = "GET";
        opt.path = path;
        opt.bearer_token = bearer;
        opt.total_timeout_ms = timeout_ms;
        return pf::net::https_json_request(opt, out_json, out_raw);
    };

    // 3. 管理员登录后台、生成单次邀请码、测试注册策略（invite_only / open / closed）与邮箱格式要求
    std::string admin_token;
    std::string invite_code;
    {
        std::string admin_verifier;
        std::array<uint8_t, 32> admin_e2ee{};
        CHECK(pf::net::derive_account_client_keys("admin", admin_pw, admin_verifier, admin_e2ee));

        pf::json::Value res;
        pf::net::HttpsResponse raw{};
        CHECK(api_post("/api/v1/auth/login", "", {{"username", "admin"}, {"login_verifier_hex", admin_verifier}}, res,
                       raw));
        CHECK(res.find("role")->as_string() == "admin");
        admin_token = res.find("session_token")->as_string();
        CHECK(!admin_token.empty());

        // 全新初始化默认必须为 invite_only 且初始邀请码列表为空（0 张预置邀请码）
        pf::json::Value init_invites;
        CHECK(api_get("/api/v1/admin/invites", admin_token, 5000, init_invites, raw));
        CHECK(init_invites.find("invites")->as_array().empty());

        // invite_only 下无邀请码注册必须被拒
        std::string alice_v_tmp;
        std::array<uint8_t, 32> tmp_k{};
        CHECK(pf::net::derive_account_client_keys("alice@example.com", "AlicePass#2027", alice_v_tmp, tmp_k));
        CHECK(!api_post("/api/v1/auth/register", "",
                        {{"username", "alice@example.com"}, {"login_verifier_hex", alice_v_tmp}}, res, raw));
        CHECK(raw.error_code == "invite_required");

        // 管理员生成 1 张单次邀请码
        CHECK(api_post("/api/v1/admin/invites", admin_token,
                       {{"count", static_cast<int64_t>(1)},
                        {"max_uses", static_cast<int64_t>(1)},
                        {"valid_seconds", static_cast<int64_t>(3600)},
                        {"note", "unit-test"}},
                       res, raw));
        invite_code = res.find("created")->as_array()[0].find("code")->as_string();
        CHECK(invite_code.rfind("PFI-", 0) == 0);

        // 非邮箱用户名在注册接口必须被拒（且不消耗单次邀请码）
        std::string non_email_v;
        CHECK(pf::net::derive_account_client_keys("plain_user", "AlicePass#2027", non_email_v, tmp_k));
        CHECK(!api_post("/api/v1/auth/register", "",
                        {{"username", "plain_user"}, {"login_verifier_hex", non_email_v}, {"invite_code", invite_code}},
                        res, raw));

        // 测试邀请串解析（pf.example.com#inv=<code>）
        const std::string bundle = "pf.example.com#inv=" + invite_code;
        std::string parsed_h, parsed_norm, parsed_inv, perr;
        uint16_t parsed_p = 0;
        bool parsed_tls = false;
        CHECK(pf::net::parse_server_endpoint(bundle, parsed_tls, parsed_h, parsed_p, parsed_norm, parsed_inv, perr));
        CHECK(parsed_tls && parsed_h == "pf.example.com" && parsed_p == 443 && parsed_norm == "pf.example.com"
              && parsed_inv == invite_code);
    }

    // 4. Alice 凭邮箱+单次邀请码注册；开放注册 + 开启本地回环 SMTP 邮箱验证码 -> Carol 获取 6 位验证码注册；Bob 注册；关闭注册
    std::string alice_bearer;
    std::string alice_ctrl_pfc;
    std::array<uint8_t, 32> alice_e2ee_key{};
    uint64_t alice_uid = 0;

    std::string bob_bearer;
    std::string bob_ctrl_pfc;
    std::array<uint8_t, 32> bob_e2ee_key{};
    uint64_t bob_uid = 0;
    {
        std::string alice_verifier;
        CHECK(pf::net::derive_account_client_keys("Alice@Example.com", "AliceStrong#2027", alice_verifier,
                                                  alice_e2ee_key));
        pf::json::Value res;
        pf::net::HttpsResponse raw{};
        CHECK(api_post("/api/v1/auth/register", "",
                       {{"username", "Alice@Example.com"},
                        {"login_verifier_hex", alice_verifier},
                        {"invite_code", invite_code}},
                       res, raw));
        alice_uid = static_cast<uint64_t>(res.find("user_id")->as_int64());
        alice_bearer = res.find("session_token")->as_string();
        alice_ctrl_pfc = res.find("signal_token")->as_string();
        CHECK(res.find("username")->as_string() == "alice@example.com");
        CHECK(alice_ctrl_pfc.rfind("pfc_", 0) == 0);

        // 单次邀请码耗尽后再次使用必须拒绝
        std::string bob_verifier;
        CHECK(pf::net::derive_account_client_keys("Bob@Example.com", "BobStrong#2027", bob_verifier, bob_e2ee_key));
        CHECK(!api_post("/api/v1/auth/register", "",
                        {{"username", "Bob@Example.com"},
                         {"login_verifier_hex", bob_verifier},
                         {"invite_code", invite_code}},
                        res, raw));
        CHECK(raw.error_code == "invalid_invite_code");

        // 管理员切换为 open 开放注册 -> Bob 无需邀请码注册成功
        CHECK(api_post("/api/v1/admin/policy", admin_token, {{"registration_mode", "open"}}, res, raw));
        CHECK(api_post("/api/v1/auth/register", "",
                       {{"username", "Bob@Example.com"}, {"login_verifier_hex", bob_verifier}}, res, raw));
        bob_uid = static_cast<uint64_t>(res.find("user_id")->as_int64());
        bob_bearer = res.find("session_token")->as_string();
        bob_ctrl_pfc = res.find("signal_token")->as_string();

        // 启动本地 Mock SMTP 服务器，验证管理员配置 SMTP + 测试发信 + 开启 email_verification_enabled + 6 位邮箱验证码全闭环
        MockLoopbackSmtpServer mock_smtp;
        CHECK(mock_smtp.start());
        CHECK(api_post("/api/v1/admin/smtp", admin_token,
                       {{"host", "127.0.0.1"},
                        {"port", static_cast<int64_t>(mock_smtp.port())},
                        {"security", "none"},
                        {"sender_email", "notify@gmail.com"},
                        {"sender_name", "Playfast"},
                        {"username", "notify@gmail.com"},
                        {"app_password", "abcd efgh ijkl mnop"}},
                       res, raw));
        CHECK(api_post("/api/v1/admin/smtp/test", admin_token, {{"recipient_email", "admin-check@gmail.com"}}, res,
                       raw));
        CHECK(mock_smtp.delivered_count() == 1);

        CHECK(api_post("/api/v1/admin/policy", admin_token,
                       {{"registration_mode", "open"}, {"email_verification_enabled", true}}, res, raw));
        const auto probe_verify = pf::net::server_account_probe_public_info(http_url);
        CHECK(probe_verify.ok && probe_verify.email_verification_enabled);

        // 开启邮箱验证后，不填验证码直接注册必须被拒绝
        const auto no_code_reg =
            pf::net::server_account_authenticate(http_url, true, "carol@gmail.com", "CarolPass#2027", "", "");
        CHECK(!no_code_reg.ok);

        // 请求发送 6 位邮箱验证码 -> Mock SMTP 真实收到邮件并提取 6 位数字验证码
        const auto send_res = pf::net::server_account_send_email_code(http_url, "Carol@Gmail.com");
        CHECK(send_res.ok && send_res.cooldown_sec == 60);
        CHECK(mock_smtp.delivered_count() == 2);
        const std::string code6 = mock_smtp.last_verification_code();
        CHECK(code6.size() == 6);

        // 60 秒冷却期内重复请求必须被限流
        const auto cooldown_res = pf::net::server_account_send_email_code(http_url, "carol@gmail.com");
        CHECK(!cooldown_res.ok && cooldown_res.error_code == "rate_limited");

        // 填错验证码必须被拒绝
        const std::string wrong_code = (code6 == "000000") ? "111111" : "000000";
        const auto bad_code_reg =
            pf::net::server_account_authenticate(http_url, true, "carol@gmail.com", "CarolPass#2027", "", wrong_code);
        CHECK(!bad_code_reg.ok);

        // 填入真实收到的 6 位验证码 -> 注册并登录成功！
        const auto ok_code_reg =
            pf::net::server_account_authenticate(http_url, true, "Carol@Gmail.com", "CarolPass#2027", "", code6);
        CHECK(ok_code_reg.ok && ok_code_reg.username == "carol@gmail.com");
        mock_smtp.stop();
        std::printf("[auth_test] Email verification code via SMTP (send-code / 60s cooldown / wrong rejected / 6-digit OK): OK\n");

        // 管理员切换为 closed -> 拒绝新用户
        CHECK(api_post("/api/v1/admin/policy", admin_token,
                       {{"registration_mode", "closed"}, {"email_verification_enabled", false}}, res, raw));
        std::string eve_v;
        std::array<uint8_t, 32> eve_k{};
        CHECK(pf::net::derive_account_client_keys("eve@example.com", "EveStrong#2027", eve_v, eve_k));
        CHECK(!api_post("/api/v1/auth/register", "",
                        {{"username", "eve@example.com"}, {"login_verifier_hex", eve_v}}, res, raw));
        CHECK(raw.error_code == "registration_closed");
        std::printf("[auth_test] Registration policies (invite_only / single-use / open / closed): OK\n");
    }

    // 5. Alice 绑定本机被控设备 + 启动长轮询监听 + 模拟无人值守开机上线（仅凭 device_signal_token pfc_，无明文密码）
    std::string alice_dev_id;
    std::string alice_dev_pfc;
    const std::string host_dir_str = host_dir.string();
    {
        pf_host_identity hid_info{};
        char owner_sec_buf[64]{};
        char pub_hex[160]{};
        char sig_hex[256]{};
        CHECK(pf_get_host_identity(host_dir_str.c_str(), &hid_info) == PF_OK);
        CHECK(pf_get_host_owner_secret(host_dir_str.c_str(), owner_sec_buf, sizeof(owner_sec_buf)) == PF_OK);

        const uint64_t ts_ms = epoch_now_ms();
        CHECK(pf_build_host_enrollment_proof(host_dir_str.c_str(), "alice@example.com", ts_ms, pub_hex, sizeof(pub_hex),
                                             sig_hex, sizeof(sig_hex))
              == PF_OK);

        std::string owner_seal;
        CHECK(pf::net::seal_owner_device_secret(alice_e2ee_key, hid_info.device_id, hid_info.cert_fingerprint,
                                                owner_sec_buf, owner_seal));

        pf::json::Value eres;
        pf::net::HttpsResponse eraw{};
        CHECK(api_post("/api/v1/devices/enroll", alice_bearer,
                       {{"device_id", std::string(hid_info.device_id)},
                        {"host_name", "Alice-Office-PC"},
                        {"os_platform", "windows-service"},
                        {"pubkey_p256_hex", std::string(pub_hex)},
                        {"cert_fp_hex", std::string(hid_info.cert_fingerprint)},
                        {"timestamp_ms", static_cast<int64_t>(ts_ms)},
                        {"enrollment_sig_hex", std::string(sig_hex)},
                        {"owner_e2ee_seal", owner_seal}},
                       eres, eraw));
        if (eres.find("assigned_device_id") == nullptr) {
            std::fprintf(stderr, "enroll failed: %s (%s)\n", eraw.error_code.c_str(), eraw.error.c_str());
            server.stop();
            return 1;
        }
        alice_dev_id = eres.find("assigned_device_id")->as_string();
        alice_dev_pfc = eres.find("device_signal_token")->as_string();
        const uint64_t rev_before_boot = static_cast<uint64_t>(eres.find("devices_revision")->as_int64());
        CHECK(alice_dev_id == hid_info.device_id && alice_dev_pfc.rfind("pfc_", 0) == 0);

        // 先发起同账号控制端 10 秒长轮询监听（此时主机尚未开机上线，online == false）
        std::atomic<bool> watch_returned{false};
        std::atomic<bool> watch_saw_online{false};
        std::atomic<int64_t> watch_latency_ms{-1};
        std::string watched_seal;
        std::string watched_fp;
        std::atomic<uint64_t> boot_moment_ms{0};

        std::thread watcher([&]() {
            pf::json::Value mres;
            pf::net::HttpsResponse mraw{};
            const std::string path = "/api/v1/devices/mine?since_rev=" + std::to_string(rev_before_boot) + "&wait_ms=10000";
            if (api_get(path, alice_bearer, 15000, mres, mraw)) {
                const uint64_t done_ms = epoch_now_ms();
                const uint64_t bms = boot_moment_ms.load(std::memory_order_acquire);
                if (bms != 0 && done_ms >= bms) {
                    watch_latency_ms.store(static_cast<int64_t>(done_ms - bms), std::memory_order_release);
                }
                const auto &arr = mres.find("devices")->as_array();
                if (arr.size() == 1 && arr[0].find("online")->as_bool()) {
                    watched_seal = arr[0].find("owner_e2ee_seal")->as_string();
                    watched_fp = arr[0].find("cert_fp_hex")->as_string();
                    watch_saw_online.store(true, std::memory_order_release);
                }
            }
            watch_returned.store(true, std::memory_order_release);
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(!watch_returned.load(std::memory_order_acquire)); // 确认长轮询正在阻塞等待变化

        // 模拟被控端主机开机启动无人值守服务（仅持有 alice_dev_pfc）
        boot_moment_ms.store(epoch_now_ms(), std::memory_order_release);
        MiniRemoteHost host;
        CHECK(host.start(host_dir_str, udp_addr, alice_dev_pfc, err));
        watcher.join();

        CHECK(watch_saw_online.load());
        CHECK(watch_latency_ms.load() >= 0 && watch_latency_ms.load() < 1500); // 开机上线瞬间唤醒（远小于 10000ms）
        std::printf("[auth_test] Real-time same-account boot discovery woke long-poll in %lld ms: OK\n",
                    static_cast<long long>(watch_latency_ms.load()));

        // 6. 验证服务器与异账号零知识：Bob 查不到 Alice 的设备，就算拿到密文也解不开；管理后台接口亦不暴露密文
        {
            pf::json::Value bdevs;
            pf::net::HttpsResponse braw{};
            CHECK(api_get("/api/v1/devices/mine", bob_bearer, 5000, bdevs, braw));
            CHECK(bdevs.find("devices")->as_array().empty());

            std::string hacked_secret;
            CHECK(!pf::net::unseal_owner_device_secret(bob_e2ee_key, alice_dev_id, watched_fp, watched_seal,
                                                       hacked_secret));

            pf::json::Value adm_devs;
            CHECK(api_get("/api/v1/admin/devices", admin_token, 5000, adm_devs, braw));
            CHECK(adm_devs.find("devices")->as_array().size() == 1);
            CHECK(adm_devs.find("devices")->as_array()[0].find("owner_e2ee_seal") == nullptr);
        }

        // 7. 同账号免配对一键控制（2a）：即便被控端刷新了 8 位临时配对码，Alice 解封 owner_secret 仍可直接点击即控制！
        const char *rotated_guest_code = "9Z8Y7X6W";
        CHECK(pf_set_host_identity(host_dir_str.c_str(), nullptr, rotated_guest_code) == PF_OK);
        // 同步刷新运行中 host 的内存 guest access_code，验证 owner_secret 不受影响
        host.shutdown();
        MiniRemoteHost host_after_rotate;
        CHECK(host_after_rotate.start(host_dir_str, udp_addr, alice_dev_pfc, err));
        for (int i = 0; i < 60 && !host_after_rotate.sig.online(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(host_after_rotate.sig.online());

        std::string unsealed_owner_secret;
        CHECK(pf::net::unseal_owner_device_secret(alice_e2ee_key, alice_dev_id, watched_fp, watched_seal,
                                                  unsealed_owner_secret));
        CHECK(unsealed_owner_secret.rfind("pfo_", 0) == 0);

        const DialOutcome same_acct_dial =
            run_controller_dial(udp_addr, alice_ctrl_pfc, alice_dev_id, unsealed_owner_secret, true,
                                "hello-from-same-account-one-click", 4000);
        CHECK(same_acct_dial.wan_ready && same_acct_dial.quic_authenticated);
        for (int i = 0; i < 40 && host_after_rotate.clipboard_rx.load() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK(host_after_rotate.clipboard_rx.load() >= 1
              && host_after_rotate.last_clipboard == "hello-from-same-account-one-click");
        std::printf("[auth_test] Same-account one-click E2EE control (zero pairing code after guest code rotation): OK\n");

        // 等待 host 清理上一次断开状态
        for (int i = 0; i < 40 && host_after_rotate.peer_authed.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }

        // 8. 同服不同号（1）+ 管理员按用户限速（4500 kbps）：
        //    - Bob 填错配对码 -> SPAKE2 认证拒绝！
        //    - Bob 填正确的 9 位控制码 + 8 位配对码 -> 连接成功，且 RelayBindAck 通告限速为 4500 kbps！
        {
            pf::json::Value ures;
            pf::net::HttpsResponse uraw{};
            CHECK(api_post("/api/v1/admin/users/update", admin_token,
                           {{"user_id", static_cast<int64_t>(bob_uid)},
                            {"max_session_kbps", static_cast<int64_t>(4500)}},
                           ures, uraw));

            const DialOutcome bob_wrong_code =
                run_controller_dial(udp_addr, bob_ctrl_pfc, alice_dev_id, "WRONGCOD", true, "", 3500);
            CHECK(bob_wrong_code.wan_ready && !bob_wrong_code.quic_authenticated && bob_wrong_code.auth_rejected);

            const DialOutcome bob_right_code =
                run_controller_dial(udp_addr, bob_ctrl_pfc, alice_dev_id, rotated_guest_code, true,
                                    "hello-cross-account-guest", 4000, true);
            CHECK(bob_right_code.wan_ready && bob_right_code.quic_authenticated);
            CHECK(bob_right_code.observed_relay_max_kbps == 4500);
            std::printf("[auth_test] Cross-account (wrong code rejected, 9-digit+8-char code OK, 4500 kbps cap): OK\n");

            // 管理员后台查看活跃会话并强制踢出该中继槽位
            pf::json::Value sres;
            CHECK(api_get("/api/v1/admin/sessions", admin_token, 5000, sres, uraw));
            const auto &sessions = sres.find("sessions")->as_array();
            CHECK(!sessions.empty());
            const int64_t latest_offer_id = sessions[0].find("offer_id")->as_int64();
            CHECK(sessions[0].find("max_kbps")->as_int64() == 4500);
            CHECK(api_post("/api/v1/admin/sessions/kick", admin_token, {{"offer_id", latest_offer_id}}, ures, uraw));
        }

        // 9. 管理员禁用 Alice 账号 -> API 会话即刻 401、在线主机即刻踢下线、其 pfc_ 信令包进入 0 字节静默黑洞！
        {
            pf::json::Value ures;
            pf::net::HttpsResponse uraw{};
            CHECK(api_post("/api/v1/admin/users/update", admin_token,
                           {{"user_id", static_cast<int64_t>(alice_uid)}, {"enabled", false}}, ures, uraw));
            CHECK(!api_get("/api/v1/auth/me", alice_bearer, 5000, ures, uraw) && uraw.status_code == 401);
            CHECK(server.snapshot_stats().signaling.hosts_online == 0);

            // 用已被禁用的 alice_ctrl_pfc 发送 UDP SignalFrame v3 -> 必须 0 字节静默丢弃
            const uint64_t drops_before = server.snapshot_stats().signaling.auth_drops_silent;
            pf::net::UdpSocket probe;
            CHECK(probe.open("127.0.0.1", 0, err));
            pf::net::Endpoint srv_ep{};
            CHECK(pf::net::resolve("127.0.0.1", udp_port, srv_ep, err));
            pf::net::ServerAuthKeys revoked_keys{};
            CHECK(pf::net::derive_server_auth_keys(alice_ctrl_pfc, revoked_keys));
            pf::net::SignalHeader sh{pf::net::kSignalProtocolVersionV3, pf::net::SignalOp::client_connect_req,
                                     pf::net::SignalStatus::ok, 99, 1000};
            const auto body = pf::net::encode_client_connect_req({alice_dev_id, true, {}});
            const auto wire = pf::net::seal_signal_frame_for_keys(sh, body.data(), body.size(), revoked_keys, true);
            CHECK(probe.send_to(srv_ep, wire.data(), wire.size()));
            uint8_t rx[256];
            CHECK(probe.receive(rx, sizeof(rx), 150) == 0);
            CHECK(server.snapshot_stats().signaling.auth_drops_silent > drops_before);
            std::printf("[auth_test] Admin disable user -> instant API 401 + host offline + UDP blackhole: OK\n");
        }

        // 10. 验证管理员保护、用户自助注销账号（delete-account）、管理员删除用户（users/delete）及邀请码删除（invites/delete）
        {
            pf::json::Value dres;
            pf::net::HttpsResponse draw{};

            // 管理员账号既不可自助注销，也不可被后台删除
            const auto admin_self_del = pf::net::server_account_delete_self(http_url, admin_token, "admin", admin_pw);
            CHECK(!admin_self_del.ok && admin_self_del.error_code == "admin_protected");
            CHECK(!api_post("/api/v1/admin/users/delete", admin_token, {{"user_id", static_cast<int64_t>(1)}}, dres,
                            draw));

            // Bob 自助注销：输错密码必须拒绝（401 invalid_password），会话仍然有效
            const auto bob_wrong_del =
                pf::net::server_account_delete_self(http_url, bob_bearer, "Bob@Example.com", "WrongBobPass#2027");
            CHECK(!bob_wrong_del.ok && bob_wrong_del.error_code == "invalid_password");
            CHECK(api_get("/api/v1/auth/me", bob_bearer, 5000, dres, draw));

            // Bob 输入正确密码自助注销 -> 立即成功，Web 会话失效，UDP pfc_ 凭据落入黑洞
            const auto bob_ok_del =
                pf::net::server_account_delete_self(http_url, bob_bearer, "Bob@Example.com", "BobStrong#2027");
            CHECK(bob_ok_del.ok);
            CHECK(!api_get("/api/v1/auth/me", bob_bearer, 5000, dres, draw) && draw.status_code == 401);

            const uint64_t bob_drops_before = server.snapshot_stats().signaling.auth_drops_silent;
            pf::net::UdpSocket bprobe;
            CHECK(bprobe.open("127.0.0.1", 0, err));
            pf::net::Endpoint srv_ep{};
            CHECK(pf::net::resolve("127.0.0.1", udp_port, srv_ep, err));
            pf::net::ServerAuthKeys bob_revoked_keys{};
            CHECK(pf::net::derive_server_auth_keys(bob_ctrl_pfc, bob_revoked_keys));
            pf::net::SignalHeader bsh{pf::net::kSignalProtocolVersionV3, pf::net::SignalOp::client_connect_req,
                                      pf::net::SignalStatus::ok, 100, 1001};
            const auto bbody = pf::net::encode_client_connect_req({alice_dev_id, true, {}});
            const auto bwire = pf::net::seal_signal_frame_for_keys(bsh, bbody.data(), bbody.size(), bob_revoked_keys, true);
            CHECK(bprobe.send_to(srv_ep, bwire.data(), bwire.size()));
            uint8_t brx[256];
            CHECK(bprobe.receive(brx, sizeof(brx), 150) == 0);
            CHECK(server.snapshot_stats().signaling.auth_drops_silent > bob_drops_before);

            // 管理员删除 Alice 账号 -> Alice 名下已绑定设备同步解绑清空
            CHECK(api_post("/api/v1/admin/users/delete", admin_token, {{"user_id", static_cast<int64_t>(alice_uid)}},
                           dres, draw));
            pf::json::Value after_devs;
            CHECK(api_get("/api/v1/admin/devices", admin_token, 5000, after_devs, draw));
            CHECK(after_devs.find("devices")->as_array().empty());

            pf::json::Value after_users;
            CHECK(api_get("/api/v1/admin/users", admin_token, 5000, after_users, draw));
            for (const auto &u : after_users.find("users")->as_array()) {
                const uint64_t uid = static_cast<uint64_t>(u.find("user_id")->as_int64());
                CHECK(uid != alice_uid && uid != bob_uid);
            }

            // 邀请码作废后彻底删除记录
            CHECK(api_post("/api/v1/admin/invites/revoke", admin_token, {{"code", invite_code}}, dres, draw));
            CHECK(api_post("/api/v1/admin/invites/delete", admin_token, {{"code", invite_code}}, dres, draw));
            pf::json::Value after_invs;
            CHECK(api_get("/api/v1/admin/invites", admin_token, 5000, after_invs, draw));
            CHECK(after_invs.find("invites")->as_array().empty());
            std::printf("[auth_test] Self-service delete-account + Admin delete-user + Invite delete: OK\n");
        }

        host_after_rotate.shutdown();
    }

    server.stop();
    std::filesystem::remove_all(tmp_root, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "server_auth_admin_test FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("server_auth_admin_test passed\n");
    return 0;
}
