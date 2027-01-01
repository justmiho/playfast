// playfast-server：独立跨平台信令 + 高并发 4 字节裸 UDP 中继 + 纯净 HTTP 账密与统一网页门户后端。
//
// 特点：
//   - UDP :36881 承载信令与 4B 零拷贝中继；HTTP 127.0.0.1:36882 承载 /api/v1/* 与统一网页门户（公网 HTTPS 交由前置 Caddy 处理）；
//   - 首次启动自动创建 admin 管理员账号并单次醒目打印初始密码；
//   - 零 GUI / FFmpeg / D3D11 依赖，Windows 原生 RIO 与 Linux SO_REUSEPORT+CBPF+recvmmsg/sendmmsg 双高性能后端。

#include "server_instance.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int)
{
    g_stop.store(true, std::memory_order_release);
}

bool parse_u32(const char *s, uint32_t max_val, uint32_t &out)
{
    if (s == nullptr || *s == '\0') {
        return false;
    }
    char *end = nullptr;
    const unsigned long v = std::strtoul(s, &end, 10);
    if (end == s || *end != '\0' || v > max_val) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

void print_usage()
{
    std::fprintf(stderr,
                 "playfast-server %s - UDP signaling/relay + HTTP account & web portal backend\n"
                 "\n"
                 "usage: playfast-server [options]\n"
                 "  -p, --port <1..65535>        UDP port for signaling & relay (default: %u)\n"
                 "  --http-port <1..65535>       TCP port for HTTP API & Web Portal behind Caddy (default: 36882)\n"
                 "  --http-bind <ipv4>           Bind IPv4 for HTTP API & Web Portal (default: 127.0.0.1)\n"
                 "  --bind <ipv4>                Local bind IPv4 address for UDP relay (default: 0.0.0.0)\n"
                 "  --data-dir <dir>             Directory for auth_store.json & devices.tab (default: ./data)\n"
                 "  --reset-admin-password       Reset 'admin' password, print the new password once, and run\n"
                 "  --admin-password <pw>        Set initial/reset 'admin' password explicitly (or env PF_ADMIN_PASSWORD)\n"
                 "  --max-session-kbps <kbps>    Default per-session relay bandwidth cap, 0=unlimited (default: 20000)\n"
                 "  --workers <n>                Relay worker threads (Linux single-port CBPF or multi-port)\n"
                 "  --relay-port <base_port>     Optional extra relay port base for multi-core Windows pools\n"
                 "  --public-ip <ipv4>           Optional public IPv4 advertised in relay grants\n"
                 "  --light                      Low-memory profile for small self-hosted deployments\n"
                 "  --max-slots <64..262144>     Max relay slots per worker (default: 16384; --light: 1024)\n"
                 "  --socket-buf-mb <1..64>      Per-worker UDP SO_RCVBUF/SO_SNDBUF in MiB (default: auto)\n"
                 "  --stats-interval <sec>       Periodic stats log interval, 0=off (default: 30)\n"
                 "  --duration <sec>             Exit after 1..86400 seconds, 0=run indefinitely (default: 0)\n"
                 "  -h, --help                   Show this help\n",
                 PF_VERSION_STRING, static_cast<unsigned>(pf::net::kDefaultServerPort));
}

} // namespace

int main(int argc, char *argv[])
{
    pf::srv::ServerConfig cfg{};
    uint32_t stats_interval_sec = 30;
    uint32_t duration_sec = 0;

#if defined(_WIN32)
    {
        char *env_pw = nullptr;
        size_t env_len = 0;
        if (_dupenv_s(&env_pw, &env_len, "PF_ADMIN_PASSWORD") == 0 && env_pw != nullptr) {
            if (*env_pw != '\0') {
                cfg.admin_password_override = env_pw;
            }
            std::free(env_pw);
        }
    }
#else
    if (const char *env_pw = std::getenv("PF_ADMIN_PASSWORD"); env_pw != nullptr && *env_pw != '\0') {
        cfg.admin_password_override = env_pw;
    }
#endif

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto need = [&](const char *flag) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "playfast-server: %s requires a value\n", flag);
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        }
        if (arg == "-p" || arg == "--port") {
            const char *val = need("--port");
            uint32_t p = 0;
            if (val == nullptr || !parse_u32(val, 65535u, p) || p == 0) {
                std::fprintf(stderr, "playfast-server: invalid --port (must be 1..65535)\n");
                return 2;
            }
            cfg.port = static_cast<uint16_t>(p);
        } else if (arg == "--http-port" || arg == "--https-port") {
            const char *val = need("--http-port");
            uint32_t hp = 0;
            if (val == nullptr || !parse_u32(val, 65535u, hp) || hp == 0) {
                std::fprintf(stderr, "playfast-server: invalid --http-port (must be 1..65535)\n");
                return 2;
            }
            cfg.http_port = static_cast<uint16_t>(hp);
        } else if (arg == "--bind") {
            const char *val = need("--bind");
            if (val == nullptr) {
                return 2;
            }
            cfg.bind_ip = val;
        } else if (arg == "--http-bind" || arg == "--admin-bind") {
            const char *val = need("--http-bind");
            if (val == nullptr) {
                return 2;
            }
            cfg.http_bind_ip = val;
        } else if (arg == "--reset-admin-password") {
            cfg.reset_admin_password = true;
        } else if (arg == "--admin-password") {
            const char *val = need("--admin-password");
            if (val == nullptr) {
                return 2;
            }
            cfg.admin_password_override = val;
        } else if (arg == "--reset-key") {
            cfg.reset_key = true;
        } else if (arg == "--data-dir") {
            const char *val = need("--data-dir");
            if (val == nullptr) {
                return 2;
            }
            cfg.data_dir = val;
        } else if (arg == "--max-session-kbps") {
            const char *val = need("--max-session-kbps");
            if (val == nullptr || !parse_u32(val, 10'000'000u, cfg.max_session_kbps)) {
                std::fprintf(stderr, "playfast-server: invalid --max-session-kbps\n");
                return 2;
            }
        } else if (arg == "--workers") {
            const char *val = need("--workers");
            if (val == nullptr || !parse_u32(val, 64u, cfg.workers) || cfg.workers == 0) {
                std::fprintf(stderr, "playfast-server: invalid --workers (1..64)\n");
                return 2;
            }
        } else if (arg == "--relay-port") {
            const char *val = need("--relay-port");
            uint32_t rp = 0;
            if (val == nullptr || !parse_u32(val, 65535u, rp)) {
                std::fprintf(stderr, "playfast-server: invalid --relay-port\n");
                return 2;
            }
            cfg.relay_base_port = static_cast<uint16_t>(rp);
        } else if (arg == "--public-ip") {
            const char *val = need("--public-ip");
            if (val == nullptr) {
                return 2;
            }
            cfg.public_relay_ip = val;
        } else if (arg == "--light") {
            cfg.max_slots_per_worker = 1024u;
            cfg.socket_buf_bytes = 4u * 1024u * 1024u;
            cfg.rio_queue_depth = 256u;
            cfg.signal_queue_depth = 256u;
        } else if (arg == "--max-slots") {
            const char *val = need("--max-slots");
            uint32_t ms = 0;
            if (val == nullptr || !parse_u32(val, pf::net::kMaxSlotIndex + 1u, ms) || ms < 64u) {
                std::fprintf(stderr, "playfast-server: invalid --max-slots (64..%u)\n",
                             static_cast<unsigned>(pf::net::kMaxSlotIndex + 1u));
                return 2;
            }
            cfg.max_slots_per_worker = ms;
        } else if (arg == "--socket-buf-mb") {
            const char *val = need("--socket-buf-mb");
            uint32_t mb = 0;
            if (val == nullptr || !parse_u32(val, 64u, mb) || mb == 0) {
                std::fprintf(stderr, "playfast-server: invalid --socket-buf-mb (1..64)\n");
                return 2;
            }
            cfg.socket_buf_bytes = mb * 1024u * 1024u;
        } else if (arg == "--stats-interval") {
            const char *val = need("--stats-interval");
            if (val == nullptr || !parse_u32(val, 86400u, stats_interval_sec)) {
                std::fprintf(stderr, "playfast-server: invalid --stats-interval\n");
                return 2;
            }
        } else if (arg == "--duration") {
            const char *val = need("--duration");
            if (val == nullptr || !parse_u32(val, 86400u, duration_sec)) {
                std::fprintf(stderr, "playfast-server: invalid --duration\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "playfast-server: unknown argument '%.*s'\n", static_cast<int>(arg.size()), arg.data());
            print_usage();
            return 2;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    pf::srv::PlayfastServer server;
    std::string error;
    if (!server.start(cfg, error)) {
        std::fprintf(stderr, "playfast-server: failed to start: %s\n", error.c_str());
        return 1;
    }

    const pf::srv::ServerStatsSnapshot init_s = server.snapshot_stats();
    const std::string http_ip = cfg.http_bind_ip.empty() ? "127.0.0.1" : cfg.http_bind_ip;
    std::fprintf(stderr,
                 "[server] listening on UDP %s:%u (signaling+relay, backend=%s, workers=%zu) & HTTP %s:%u (portal+API)\n",
                 cfg.bind_ip.c_str(), static_cast<unsigned>(init_s.signaling_port), init_s.io_backend.c_str(),
                 init_s.relay_ports.size(), http_ip.c_str(), static_cast<unsigned>(init_s.http_port));
    std::fflush(stderr);

    const auto start_tp = std::chrono::steady_clock::now();
    auto last_stats_tp = start_tp;
    uint64_t prev_fwd_pkts = 0;
    uint64_t prev_fwd_bytes = 0;

    while (!g_stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const auto now_tp = std::chrono::steady_clock::now();
        if (duration_sec > 0
            && std::chrono::duration_cast<std::chrono::seconds>(now_tp - start_tp).count() >= duration_sec) {
            break;
        }
        if (stats_interval_sec > 0
            && std::chrono::duration_cast<std::chrono::seconds>(now_tp - last_stats_tp).count() >= stats_interval_sec) {
            const double dt = std::chrono::duration<double>(now_tp - last_stats_tp).count();
            const pf::srv::ServerStatsSnapshot s = server.snapshot_stats();
            const double pps = dt > 0.0 ? static_cast<double>(s.relay.packets_forwarded - prev_fwd_pkts) / dt : 0.0;
            const double mbps =
                dt > 0.0 ? static_cast<double>(s.relay.bytes_forwarded - prev_fwd_bytes) * 8.0 / (dt * 1e6) : 0.0;
            prev_fwd_pkts = s.relay.packets_forwarded;
            prev_fwd_bytes = s.relay.bytes_forwarded;
            last_stats_tp = now_tp;
            std::fprintf(stderr,
                         "[server] online_hosts=%llu active_slots=%llu relay=%.0f pps (%.2f Mbps) "
                         "grants=%llu silent_auth_drops=%llu rate_drops=%llu\n",
                         static_cast<unsigned long long>(s.signaling.hosts_online),
                         static_cast<unsigned long long>(s.relay.slots_active), pps, mbps,
                         static_cast<unsigned long long>(s.signaling.connect_grants),
                         static_cast<unsigned long long>(s.signaling.auth_drops_silent),
                         static_cast<unsigned long long>(s.relay.packets_dropped_ratelimit));
            std::fflush(stderr);
        }
    }

    server.stop();
    std::fprintf(stderr, "[server] stopped cleanly\n");
    return 0;
}
