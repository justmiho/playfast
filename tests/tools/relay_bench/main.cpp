// playfast-relay-bench：playfast-server 4 字节裸 UDP 中继极限 PPS / 吞吐 / 延迟压测工具。
//
// 流程：
//   1. 启动真实 PlayfastServer（支持单端口 RIO 与多端口多核 RIO / Linux recvmmsg）；
//   2. 为 N 个并发会话分配真实槽位，并从客户端/被控端 UDP socket 完成真实 0x0A RelayBind -> 0x0B RelayBindAck 双向握手；
//   3. 按最大冲刷模式（--target-mbps 0）或定速流媒体负载模式（--target-mbps <M>）双向/单向发送 1204B（4B 头 + 1200B 载荷）包；
//   4. 统计服务端真实转发 PPS / Gbps、接收端交付率、以及端到端回环转发延迟 p50 / p95 / p99（微秒）。

#include "net/wan_protocol.h"
#include "server_instance.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <winsock2.h>
#    include <ws2tcpip.h>
using BenchSocket = SOCKET;
constexpr BenchSocket kInvalidSock = INVALID_SOCKET;
#else
#    include <arpa/inet.h>
#    include <fcntl.h>
#    include <netinet/in.h>
#    include <sys/socket.h>
#    include <unistd.h>
using BenchSocket = int;
constexpr BenchSocket kInvalidSock = -1;
#endif

namespace {

void close_sock(BenchSocket s)
{
    if (s == kInvalidSock) {
        return;
    }
#if defined(_WIN32)
    closesocket(s);
#else
    close(s);
#endif
}

BenchSocket open_udp_loopback(int buf_bytes)
{
    BenchSocket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSock) {
        return kInvalidSock;
    }
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf_bytes), sizeof(buf_bytes));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buf_bytes), sizeof(buf_bytes));

#if defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL connreset = FALSE;
    DWORD returned = 0;
    constexpr DWORD kSioUdpConnreset = 0x9800000Cu;
    WSAIoctl(s, kSioUdpConnreset, &connreset, sizeof(connreset), nullptr, 0, &returned, nullptr, nullptr);
#else
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        close_sock(s);
        return kInvalidSock;
    }
    return s;
}

sockaddr_in make_loopback_addr(uint16_t port)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    return addr;
}

void put_u64_le(uint8_t *dst, uint64_t v)
{
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

uint64_t get_u64_le(const uint8_t *src)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(src[i]) << (i * 8);
    }
    return v;
}

bool bind_side_sync(BenchSocket sock, const sockaddr_in &server_addr, pf::net::RelayRole role, uint32_t slot_token24,
                    const std::array<uint8_t, 16> &bind_key)
{
    uint8_t req[pf::net::kRelayBindSize]{};
    pf::net::RelayBindMsg bind_msg{};
    bind_msg.role = role;
    bind_msg.bind_seq = 1;
    bind_msg.slot_token24 = slot_token24;
    bind_msg.timestamp_ms = static_cast<uint32_t>((pf::srv::server_now_ns() / 1'000'000ull) & 0xFFFFFFFFu);
    pf::net::write_relay_bind(bind_msg, bind_key, req);

    uint8_t rx[64]{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    auto next_send = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() < deadline) {
        if (std::chrono::steady_clock::now() >= next_send) {
            sendto(sock, reinterpret_cast<const char *>(req), static_cast<int>(sizeof(req)), 0,
                   reinterpret_cast<const sockaddr *>(&server_addr), sizeof(server_addr));
            next_send = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
        }
        sockaddr_in from{};
        int from_len = sizeof(from);
#if defined(_WIN32)
        const int n = recvfrom(sock, reinterpret_cast<char *>(rx), static_cast<int>(sizeof(rx)), 0,
                               reinterpret_cast<sockaddr *>(&from), &from_len);
#else
        socklen_t fl = sizeof(from);
        const int n = static_cast<int>(recvfrom(sock, rx, sizeof(rx), 0, reinterpret_cast<sockaddr *>(&from), &fl));
        (void)from_len;
#endif
        if (n >= static_cast<int>(pf::net::kRelayBindAckSize)) {
            pf::net::RelayBindAckMsg ack{};
            if (pf::net::parse_relay_bind_ack(rx, static_cast<size_t>(n), ack) && ack.slot_token24 == slot_token24
                && ack.status == pf::net::RelayBindStatus::ok) {
                return true;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    return false;
}

struct BenchSlot {
    uint32_t slot_token24 = 0;
    sockaddr_in server_addr{};
};

struct PairWorker {
    BenchSocket tx_sock = kInvalidSock; // 模拟 Host（发 0x09 H2C 视频流）
    BenchSocket rx_sock = kInvalidSock; // 模拟 Client（收 0x09 H2C 视频流）
    std::vector<BenchSlot> slots;
    std::atomic<uint64_t> tx_packets{0};
    std::atomic<uint64_t> tx_bytes{0};
    std::atomic<uint64_t> rx_packets{0};
    std::atomic<uint64_t> rx_bytes{0};
    std::vector<uint32_t> latency_ns;
};

void print_usage()
{
    std::printf("Usage: playfast-relay-bench [options]\n"
                "  --sessions <N>          Active relay slots (default: 200)\n"
                "  --seconds <sec>         Measurement duration in seconds (default: 5)\n"
                "  --workers <N>           Server relay worker threads (default: 1)\n"
                "  --port <port>           Server signaling/base port (default: 0 = ephemeral)\n"
                "  --relay-port <base>     Optional Windows multi-port relay base port (default: 0 = single-port)\n"
                "  --payload-bytes <B>     Inner payload bytes (default: 1200 -> 1204B wire)\n"
                "  --target-mbps <M>       Total target Mbps across all sessions (default: 0 = max blast)\n"
                "  --max-session-kbps <K>  Per-session server rate cap in kbps (default: 0 = unlimited)\n"
                "  --pairs <N>             Benchmark generator thread pairs (default: max(2, workers * 2))\n");
}

} // namespace

int main(int argc, char **argv)
{
    uint32_t sessions = 200;
    uint32_t seconds = 5;
    uint32_t workers = 1;
    uint16_t port = 0;
    uint16_t relay_port = 0;
    uint32_t payload_bytes = 1200;
    uint32_t target_mbps = 0;
    uint32_t max_session_kbps = 0;
    uint32_t pair_count = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_val = [&](const char *flag) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %s\n", flag);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        }
        if (arg == "--sessions") {
            sessions = static_cast<uint32_t>(std::strtoul(need_val("--sessions"), nullptr, 10));
        } else if (arg == "--seconds") {
            seconds = static_cast<uint32_t>(std::strtoul(need_val("--seconds"), nullptr, 10));
        } else if (arg == "--workers") {
            workers = static_cast<uint32_t>(std::strtoul(need_val("--workers"), nullptr, 10));
        } else if (arg == "--port") {
            port = static_cast<uint16_t>(std::strtoul(need_val("--port"), nullptr, 10));
        } else if (arg == "--relay-port") {
            relay_port = static_cast<uint16_t>(std::strtoul(need_val("--relay-port"), nullptr, 10));
        } else if (arg == "--payload-bytes") {
            payload_bytes = static_cast<uint32_t>(std::strtoul(need_val("--payload-bytes"), nullptr, 10));
        } else if (arg == "--target-mbps") {
            target_mbps = static_cast<uint32_t>(std::strtoul(need_val("--target-mbps"), nullptr, 10));
        } else if (arg == "--max-session-kbps") {
            max_session_kbps = static_cast<uint32_t>(std::strtoul(need_val("--max-session-kbps"), nullptr, 10));
        } else if (arg == "--pairs") {
            pair_count = static_cast<uint32_t>(std::strtoul(need_val("--pairs"), nullptr, 10));
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            print_usage();
            return 2;
        }
    }

    sessions = std::clamp<uint32_t>(sessions, 1u, 16000u);
    seconds = std::clamp<uint32_t>(seconds, 1u, 600u);
    workers = std::clamp<uint32_t>(workers, 1u, 32u);
    payload_bytes = std::clamp<uint32_t>(payload_bytes, 16u, 1400u);
    const size_t wire_bytes = pf::net::kRelayHeaderSize + payload_bytes;

#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
#endif

    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path()
        / ("playfast_relay_bench_" + std::to_string(pf::srv::server_now_ns() & 0xFFFFFFFFull));
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);

    pf::srv::ServerConfig cfg{};
    cfg.bind_ip = "127.0.0.1";
    cfg.port = port;
    cfg.relay_base_port = relay_port;
    cfg.workers = workers;
    cfg.max_slots_per_worker = std::max<uint32_t>(sessions + 128u, 1024u);
    cfg.max_session_kbps = max_session_kbps;
    cfg.slot_idle_timeout_sec = 120;
    cfg.data_dir = tmp_dir.string();
    cfg.suppress_startup_banner = true;

    pf::srv::PlayfastServer server;
    std::string err;
    if (!server.start(cfg, err)) {
        std::fprintf(stderr, "Failed to start PlayfastServer: %s\n", err.c_str());
        std::filesystem::remove_all(tmp_dir, ec);
        return 1;
    }

    const pf::srv::ServerStatsSnapshot init_stats = server.snapshot_stats();
    const uint32_t active_workers = static_cast<uint32_t>(init_stats.relay_ports.size());
    if (pair_count == 0) {
        pair_count = std::min<uint32_t>(sessions, std::max<uint32_t>(2u, active_workers * 2u));
    } else {
        pair_count = std::clamp<uint32_t>(pair_count, 1u, sessions);
    }

    std::vector<std::unique_ptr<PairWorker>> pairs;
    pairs.reserve(pair_count);
    for (uint32_t p = 0; p < pair_count; ++p) {
        auto pw = std::make_unique<PairWorker>();
        pw->tx_sock = open_udp_loopback(16 * 1024 * 1024);
        pw->rx_sock = open_udp_loopback(16 * 1024 * 1024);
        if (pw->tx_sock == kInvalidSock || pw->rx_sock == kInvalidSock) {
            std::fprintf(stderr, "Failed to open benchmark UDP sockets\n");
            server.stop();
            std::filesystem::remove_all(tmp_dir, ec);
            return 1;
        }
        pw->latency_ns.reserve(200000);
        pairs.push_back(std::move(pw));
    }

    // 分配并完成全部 N 个会话的真实 0x0A RelayBind 握手。
    for (uint32_t s = 0; s < sessions; ++s) {
        pf::srv::RelayAllocation alloc{};
        if (!server.allocate_direct_bench_slot(max_session_kbps, alloc)) {
            std::fprintf(stderr, "Failed to allocate relay slot %u\n", s);
            server.stop();
            std::filesystem::remove_all(tmp_dir, ec);
            return 1;
        }
        PairWorker &pw = *pairs[s % pair_count];
        const sockaddr_in srv_addr = make_loopback_addr(alloc.relay_port);
        if (!bind_side_sync(pw.rx_sock, srv_addr, pf::net::RelayRole::client, alloc.slot_token24,
                            alloc.client_bind_key)
            || !bind_side_sync(pw.tx_sock, srv_addr, pf::net::RelayRole::host, alloc.slot_token24,
                               alloc.host_bind_key)) {
            std::fprintf(stderr, "RelayBind handshake failed on session %u (port %u)\n", s,
                         static_cast<unsigned>(alloc.relay_port));
            server.stop();
            std::filesystem::remove_all(tmp_dir, ec);
            return 1;
        }
        pw.slots.push_back(BenchSlot{alloc.slot_token24, srv_addr});
    }

    std::atomic<bool> start_flag{false};
    std::atomic<bool> stop_tx{false};
    std::atomic<bool> stop_rx{false};

    // 接收线程：尽量清空接收缓冲，并按每 8 包采样一次端到端微秒延迟。
    std::vector<std::thread> rx_threads;
    rx_threads.reserve(pair_count);
    for (uint32_t p = 0; p < pair_count; ++p) {
        rx_threads.emplace_back([&, p] {
            PairWorker &pw = *pairs[p];
            std::vector<uint8_t> buf(2048);
            uint64_t sample_counter = 0;
            while (!stop_rx.load(std::memory_order_acquire)) {
                bool got_any = false;
                for (int burst = 0; burst < 128; ++burst) {
                    sockaddr_in from{};
#if defined(_WIN32)
                    int from_len = sizeof(from);
                    const int n = recvfrom(pw.rx_sock, reinterpret_cast<char *>(buf.data()),
                                           static_cast<int>(buf.size()), 0, reinterpret_cast<sockaddr *>(&from),
                                           &from_len);
#else
                    socklen_t from_len = sizeof(from);
                    const int n = static_cast<int>(recvfrom(pw.rx_sock, buf.data(), buf.size(), 0,
                                                            reinterpret_cast<sockaddr *>(&from), &from_len));
#endif
                    if (n <= 0) {
                        break;
                    }
                    got_any = true;
                    pw.rx_packets.fetch_add(1, std::memory_order_relaxed);
                    pw.rx_bytes.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);

                    if (n >= static_cast<int>(pf::net::kRelayHeaderSize + 8u) && (++sample_counter & 7u) == 0u
                        && pw.latency_ns.size() < 200000u) {
                        const uint64_t sent_ns = get_u64_le(buf.data() + pf::net::kRelayHeaderSize);
                        const uint64_t now_ns = pf::srv::server_now_ns();
                        if (now_ns >= sent_ns) {
                            const uint64_t diff = now_ns - sent_ns;
                            if (diff < 1'000'000'000ull) {
                                pw.latency_ns.push_back(static_cast<uint32_t>(diff));
                            }
                        }
                    }
                }
                if (!got_any) {
                    std::this_thread::yield();
                }
            }
        });
    }

    // 发送线程：轮询本组全部槽位发送 4B 0x09 裸中继包（内嵌发送时间戳）。
    const double bytes_per_sec_per_pair =
        (target_mbps > 0) ? (static_cast<double>(target_mbps) * 125000.0 / static_cast<double>(pair_count)) : 0.0;
    std::vector<std::thread> tx_threads;
    tx_threads.reserve(pair_count);
    for (uint32_t p = 0; p < pair_count; ++p) {
        tx_threads.emplace_back([&, p] {
            PairWorker &pw = *pairs[p];
            std::vector<uint8_t> pkt(wire_bytes, 0x5Au);
            while (!start_flag.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const uint64_t t0 = pf::srv::server_now_ns();
            uint64_t sent_bytes_local = 0;
            size_t slot_cursor = 0;
            while (!stop_tx.load(std::memory_order_acquire)) {
                if (bytes_per_sec_per_pair > 0.0) {
                    const double elapsed_s = static_cast<double>(pf::srv::server_now_ns() - t0) * 1e-9;
                    const double allowed_bytes = elapsed_s * bytes_per_sec_per_pair + static_cast<double>(wire_bytes * 2);
                    if (static_cast<double>(sent_bytes_local) > allowed_bytes) {
                        std::this_thread::yield();
                        continue;
                    }
                }
                const BenchSlot &slot = pw.slots[slot_cursor];
                slot_cursor = (slot_cursor + 1u) % pw.slots.size();

                pf::net::write_relay_header(pf::net::kWireRelayH2C, slot.slot_token24, pkt.data());
                const uint64_t now_ns = pf::srv::server_now_ns();
                put_u64_le(pkt.data() + pf::net::kRelayHeaderSize, now_ns);

                const int sent = sendto(pw.tx_sock, reinterpret_cast<const char *>(pkt.data()),
                                        static_cast<int>(pkt.size()), 0,
                                        reinterpret_cast<const sockaddr *>(&slot.server_addr),
                                        sizeof(slot.server_addr));
                if (sent > 0) {
                    sent_bytes_local += static_cast<uint64_t>(sent);
                    pw.tx_packets.fetch_add(1, std::memory_order_relaxed);
                    pw.tx_bytes.fetch_add(static_cast<uint64_t>(sent), std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    const uint64_t bench_start_ns = pf::srv::server_now_ns();
    start_flag.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    stop_tx.store(true, std::memory_order_release);
    const uint64_t bench_end_ns = pf::srv::server_now_ns();

    for (auto &t : tx_threads) {
        t.join();
    }
    // 留 80 ms 把在途回环包全部收干。
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    stop_rx.store(true, std::memory_order_release);
    for (auto &t : rx_threads) {
        t.join();
    }

    const pf::srv::ServerStatsSnapshot final_stats = server.snapshot_stats();

    uint64_t total_tx_pkts = 0;
    uint64_t total_tx_bytes = 0;
    uint64_t total_rx_pkts = 0;
    uint64_t total_rx_bytes = 0;
    std::vector<uint32_t> all_lat_ns;
    for (const auto &pw : pairs) {
        total_tx_pkts += pw->tx_packets.load(std::memory_order_relaxed);
        total_tx_bytes += pw->tx_bytes.load(std::memory_order_relaxed);
        total_rx_pkts += pw->rx_packets.load(std::memory_order_relaxed);
        total_rx_bytes += pw->rx_bytes.load(std::memory_order_relaxed);
        all_lat_ns.insert(all_lat_ns.end(), pw->latency_ns.begin(), pw->latency_ns.end());
        close_sock(pw->tx_sock);
        close_sock(pw->rx_sock);
    }

    server.stop();
    std::filesystem::remove_all(tmp_dir, ec);

    const double dur_s = std::max(0.001, static_cast<double>(bench_end_ns - bench_start_ns) * 1e-9);
    const double relay_pps = static_cast<double>(final_stats.relay.packets_forwarded) / dur_s;
    const double relay_gbps = (static_cast<double>(final_stats.relay.bytes_forwarded) * 8.0) / (dur_s * 1e9);
    const double rx_pps = static_cast<double>(total_rx_pkts) / dur_s;
    const double rx_gbps = (static_cast<double>(total_rx_bytes) * 8.0) / (dur_s * 1e9);
    const double delivery_pct =
        total_tx_pkts > 0 ? (100.0 * static_cast<double>(total_rx_pkts) / static_cast<double>(total_tx_pkts)) : 0.0;

    double p50_us = 0.0;
    double p95_us = 0.0;
    double p99_us = 0.0;
    double max_us = 0.0;
    if (!all_lat_ns.empty()) {
        std::sort(all_lat_ns.begin(), all_lat_ns.end());
        auto pct = [&](double q) -> double {
            const size_t idx = std::min(all_lat_ns.size() - 1u,
                                        static_cast<size_t>(q * static_cast<double>(all_lat_ns.size() - 1u)));
            return static_cast<double>(all_lat_ns[idx]) / 1000.0;
        };
        p50_us = pct(0.50);
        p95_us = pct(0.95);
        p99_us = pct(0.99);
        max_us = static_cast<double>(all_lat_ns.back()) / 1000.0;
    }

    std::printf("=== playfast-relay-bench summary ===\n");
    std::printf("backend=%s workers=%u sessions=%u pairs=%u wire_bytes=%zu duration=%.2fs target_mbps=%u\n",
                final_stats.io_backend.c_str(), active_workers, sessions, pair_count, wire_bytes, dur_s, target_mbps);
    std::printf("tx_pkts=%llu rx_pkts=%llu delivery=%.2f%% server_fwd=%llu drop_unauth=%llu drop_rate=%llu\n",
                static_cast<unsigned long long>(total_tx_pkts), static_cast<unsigned long long>(total_rx_pkts),
                delivery_pct, static_cast<unsigned long long>(final_stats.relay.packets_forwarded),
                static_cast<unsigned long long>(final_stats.relay.packets_dropped_unauth),
                static_cast<unsigned long long>(final_stats.relay.packets_dropped_ratelimit));
    std::printf("server_relay: %.0f pps (%.2f Gbps) | receiver_delivered: %.0f pps (%.2f Gbps)\n",
                relay_pps, relay_gbps, rx_pps, rx_gbps);
    std::printf("e2e_loopback_latency_us (samples=%zu): p50=%.1f p95=%.1f p99=%.1f max=%.1f\n",
                all_lat_ns.size(), p50_us, p95_us, p99_us, max_us);

#if defined(_WIN32)
    WSACleanup();
#endif
    return (final_stats.relay.packets_forwarded > 0 && total_rx_pkts > 0) ? 0 : 1;
}
