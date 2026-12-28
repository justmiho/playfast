// Windows 高性能中继 Worker 后端：原生 Winsock Registered I/O (RIO) 锁页批量队列（并带自动非阻塞批量回退）。
#if defined(_WIN32)

#include "relay_worker.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include "net/bind_error.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <future>
#include <vector>

namespace pf::srv {

namespace {

constexpr uint32_t kDefaultRioDepth = 1024;
constexpr uint32_t kLightRioDepth = 256;
constexpr uint32_t kRioBufStride = 2048; // 每包 2048 B（对齐缓存行，远大于 1204 B 中继包上限）
constexpr uint32_t kRioBatchSize = 128;

pf::net::WireEndpoint sockaddr_to_wire(const SOCKADDR_INET &sa)
{
    pf::net::WireEndpoint ep{};
    if (sa.si_family == AF_INET) {
        ep.addr_be = ntohl(sa.Ipv4.sin_addr.s_addr);
        ep.port_be = ntohs(sa.Ipv4.sin_port);
    }
    return ep;
}

void wire_to_sockaddr(const pf::net::WireEndpoint &ep, SOCKADDR_INET &out)
{
    std::memset(&out, 0, sizeof(out));
    out.Ipv4.sin_family = AF_INET;
    out.Ipv4.sin_addr.s_addr = htonl(ep.addr_be);
    out.Ipv4.sin_port = htons(ep.port_be);
}

struct WinWorkerState {
    HANDLE wake_event = nullptr;
};

bool init_winsock_once()
{
    static const bool ok = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}

void configure_udp_socket(SOCKET sock, uint32_t socket_buf_bytes)
{
    const int buf_bytes = static_cast<int>(std::clamp<uint32_t>(socket_buf_bytes, 256u * 1024u, 64u * 1024u * 1024u));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf_bytes), sizeof(buf_bytes));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buf_bytes), sizeof(buf_bytes));
    BOOL connreset = FALSE;
    DWORD ignored = 0;
    WSAIoctl(sock, SIO_UDP_CONNRESET, &connreset, sizeof(connreset), nullptr, 0, &ignored, nullptr, nullptr);
}

bool bind_ipv4_socket(SOCKET sock, const std::string &bind_ip, uint16_t port, uint16_t &out_bound_port,
                      std::string &error)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (bind_ip.empty() || bind_ip == "0.0.0.0") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else if (inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) != 1) {
        error = "invalid IPv4 bind address: " + bind_ip;
        return false;
    }
    if (bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        error = pf::net::bind_error(bind_ip, port, WSAGetLastError());
        return false;
    }
    int addr_len = sizeof(addr);
    if (getsockname(sock, reinterpret_cast<sockaddr *>(&addr), &addr_len) != 0) {
        error = "getsockname failed";
        return false;
    }
    out_bound_port = ntohs(addr.sin_port);
    return true;
}

} // namespace

bool RelayWorker::start(const RelayWorkerConfig &config, DynamicSpscRing<SignalPacketItem> *sig_rx_queue,
                        DynamicSpscRing<SignalPacketItem> *sig_tx_queue, std::string &error)
{
    stop();
    if (!init_winsock_once()) {
        error = "WSAStartup failed";
        return false;
    }
    config_ = config;
    table_ = RelaySlotTable(config.max_slots, config.slot_idle_timeout_sec);
    sig_rx_queue_ = sig_rx_queue;
    sig_tx_queue_ = sig_tx_queue;
    stop_.store(false, std::memory_order_release);
    bound_port_.store(0, std::memory_order_release);

    auto *st = new WinWorkerState();
    st->wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (st->wake_event == nullptr) {
        delete st;
        error = "CreateEventW failed";
        return false;
    }
    platform_state_ = st;

    std::promise<std::string> ready_promise;
    std::future<std::string> ready_future = ready_promise.get_future();

    thread_ = std::thread([this, ready = std::move(ready_promise)]() mutable {
        if (config_.pin_cpu_index >= 0 && config_.pin_cpu_index < 64) {
            SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(1ull << config_.pin_cpu_index));
        }

        // 优先尝试原生 Winsock Registered I/O (RIO)
        SOCKET sock = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_REGISTERED_IO);
        RIO_EXTENSION_FUNCTION_TABLE rio{};
        bool use_rio = false;
        if (sock != INVALID_SOCKET) {
            GUID rio_guid = WSAID_MULTIPLE_RIO;
            DWORD bytes = 0;
            if (WSAIoctl(sock, SIO_GET_MULTIPLE_EXTENSION_FUNCTION_POINTER, &rio_guid, sizeof(rio_guid), &rio,
                         sizeof(rio), &bytes, nullptr, nullptr)
                == 0) {
                use_rio = true;
            } else {
                closesocket(sock);
                sock = INVALID_SOCKET;
            }
        }
        if (sock == INVALID_SOCKET) {
            sock = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED);
            if (sock == INVALID_SOCKET) {
                ready.set_value("WSASocketW failed");
                return;
            }
        }

        const uint32_t default_sock_buf =
            (config_.max_slots <= 2048u) ? (4u * 1024u * 1024u) : (32u * 1024u * 1024u);
        const uint32_t sock_buf_bytes = config_.socket_buf_bytes != 0 ? config_.socket_buf_bytes : default_sock_buf;
        configure_udp_socket(sock, sock_buf_bytes);
        uint16_t actual_port = 0;
        std::string bind_err;
        if (!bind_ipv4_socket(sock, config_.bind_ip, config_.listen_port, actual_port, bind_err)) {
            closesocket(sock);
            ready.set_value(bind_err);
            return;
        }

        auto *state = static_cast<WinWorkerState *>(platform_state_);
        auto publish_stats = [&]() {
            const RelayWorkerStats &s = table_.stats();
            stat_pkts_fwd_.store(s.packets_forwarded, std::memory_order_relaxed);
            stat_bytes_fwd_.store(s.bytes_forwarded, std::memory_order_relaxed);
            stat_drop_unauth_.store(s.packets_dropped_unauth, std::memory_order_relaxed);
            stat_drop_rate_.store(s.packets_dropped_ratelimit, std::memory_order_relaxed);
            stat_bind_ok_.store(s.bind_requests_ok, std::memory_order_relaxed);
            stat_bind_rej_.store(s.bind_requests_rejected, std::memory_order_relaxed);
            stat_slots_active_.store(s.slots_active, std::memory_order_relaxed);
        };

        if (use_rio) {
            // 统一页对齐锁页缓冲池（RX/TX 共享同一块已注册内存）：
            // 中继数据包转发时直接把刚收完的缓冲槽原地递交 RIOSendEx（零 memcpy），
            // 并配合 RIO_MSG_DEFER + RIO_MSG_COMMIT_ONLY 将每 128 包的 RX/TX 系统调用压缩为各 1 次。
            const uint32_t default_rio_depth = (config_.max_slots <= 2048u) ? kLightRioDepth : kDefaultRioDepth;
            const uint32_t rio_rx_depth =
                std::clamp<uint32_t>(config_.rio_queue_depth != 0 ? config_.rio_queue_depth : default_rio_depth,
                                     128u, 4096u);
            const uint32_t rio_tx_depth = rio_rx_depth;
            const uint32_t rio_total_bufs = rio_rx_depth + rio_tx_depth;
            const size_t data_bytes = static_cast<size_t>(rio_total_bufs) * kRioBufStride;
            const size_t addr_bytes = static_cast<size_t>(rio_total_bufs) * sizeof(SOCKADDR_INET);
            const size_t total_slab = data_bytes + addr_bytes;

            auto *slab = static_cast<uint8_t *>(
                VirtualAlloc(nullptr, total_slab, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            RIO_BUFFERID buf_id = (slab != nullptr)
                ? rio.RIORegisterBuffer(reinterpret_cast<PCHAR>(slab), static_cast<DWORD>(total_slab))
                : RIO_INVALID_BUFFERID;

            HANDLE rx_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            RIO_NOTIFICATION_COMPLETION rx_notify{};
            rx_notify.Type = RIO_EVENT_COMPLETION;
            rx_notify.Event.EventHandle = rx_event;
            rx_notify.Event.NotifyReset = TRUE;

            RIO_CQ rx_cq = (buf_id != RIO_INVALID_BUFFERID && rx_event != nullptr)
                ? rio.RIOCreateCompletionQueue(rio_rx_depth + 128, &rx_notify)
                : RIO_INVALID_CQ;
            RIO_CQ tx_cq = (rx_cq != RIO_INVALID_CQ) ? rio.RIOCreateCompletionQueue(rio_tx_depth + 128, nullptr)
                                                     : RIO_INVALID_CQ;
            RIO_RQ rq = (tx_cq != RIO_INVALID_CQ)
                ? rio.RIOCreateRequestQueue(sock, rio_rx_depth, 1, rio_tx_depth, 1, rx_cq, tx_cq, nullptr)
                : RIO_INVALID_RQ;

            if (rq != RIO_INVALID_RQ) {
                backend_name_ = "Windows-RIO";
                bound_port_.store(actual_port, std::memory_order_release);
                ready.set_value("");

                const size_t off_data = 0;
                const size_t off_addr = data_bytes;

                auto post_rx_deferred = [&](uint32_t bid) {
                    RIO_BUF data_buf{};
                    data_buf.BufferId = buf_id;
                    data_buf.Offset = static_cast<ULONG>(off_data + static_cast<size_t>(bid) * kRioBufStride);
                    data_buf.Length = kRioBufStride;

                    RIO_BUF addr_buf{};
                    addr_buf.BufferId = buf_id;
                    addr_buf.Offset = static_cast<ULONG>(off_addr + static_cast<size_t>(bid) * sizeof(SOCKADDR_INET));
                    addr_buf.Length = sizeof(SOCKADDR_INET);

                    rio.RIOReceiveEx(rq, &data_buf, 1, nullptr, &addr_buf, nullptr, nullptr, RIO_MSG_DEFER,
                                     reinterpret_cast<PVOID>(static_cast<uintptr_t>(bid)));
                };

                for (uint32_t i = 0; i < rio_rx_depth; ++i) {
                    post_rx_deferred(i);
                }
                rio.RIOReceive(rq, nullptr, 0, RIO_MSG_COMMIT_ONLY, nullptr);

                std::vector<uint32_t> free_bufs;
                free_bufs.reserve(rio_total_bufs);
                for (uint32_t i = rio_rx_depth; i < rio_total_bufs; ++i) {
                    free_bufs.push_back(i);
                }
                uint32_t tx_inflight = 0;

                RIORESULT rx_results[kRioBatchSize];
                RIORESULT tx_results[kRioBatchSize];
                uint64_t last_stat_publish_ns = 0;
                uint64_t last_sweep_ns = 0;
                bool rx_notify_armed = false;

                auto reclaim_tx = [&]() {
                    for (;;) {
                        const ULONG n = rio.RIODequeueCompletion(tx_cq, tx_results, kRioBatchSize);
                        if (n == 0 || n == RIO_CORRUPT_CQ) {
                            break;
                        }
                        for (ULONG i = 0; i < n; ++i) {
                            const uint32_t bid = static_cast<uint32_t>(tx_results[i].RequestContext);
                            if (bid < rio_total_bufs) {
                                free_bufs.push_back(bid);
                                if (tx_inflight > 0) {
                                    --tx_inflight;
                                }
                            }
                        }
                    }
                };

                // 小控制/信令回包发送（低频路径，从空闲池取槽拷贝并延迟提交）。
                auto queue_small_tx_deferred = [&](const pf::net::WireEndpoint &dst, const uint8_t *payload, size_t len,
                                                   uint32_t &pending_tx_commits) {
                    if (len == 0 || len > kRioBufStride) {
                        return;
                    }
                    if (free_bufs.empty() || tx_inflight >= rio_tx_depth) {
                        reclaim_tx();
                        if (free_bufs.empty() || tx_inflight >= rio_tx_depth) {
                            return;
                        }
                    }
                    const uint32_t bid = free_bufs.back();
                    free_bufs.pop_back();

                    const size_t d_off = off_data + static_cast<size_t>(bid) * kRioBufStride;
                    const size_t a_off = off_addr + static_cast<size_t>(bid) * sizeof(SOCKADDR_INET);
                    std::memcpy(slab + d_off, payload, len);
                    wire_to_sockaddr(dst, *reinterpret_cast<SOCKADDR_INET *>(slab + a_off));

                    RIO_BUF d_buf{buf_id, static_cast<ULONG>(d_off), static_cast<ULONG>(len)};
                    RIO_BUF a_buf{buf_id, static_cast<ULONG>(a_off), sizeof(SOCKADDR_INET)};
                    if (rio.RIOSendEx(rq, &d_buf, 1, nullptr, &a_buf, nullptr, nullptr, RIO_MSG_DEFER,
                                      reinterpret_cast<PVOID>(static_cast<uintptr_t>(bid)))) {
                        ++tx_inflight;
                        ++pending_tx_commits;
                    } else {
                        free_bufs.push_back(bid);
                    }
                };

                HANDLE wait_handles[2] = {rx_event, state->wake_event};
                uint64_t sig_routed_local = 0;

                while (!stop_.load(std::memory_order_acquire)) {
                    const uint64_t now_ns = server_now_ns();

                    // 1. 排空信令线程发来的槽位激活/释放指令（无锁 SPSC）。
                    SlotCommand cmd{};
                    while (cmd_queue_.try_pop(cmd)) {
                        table_.apply_command(cmd, now_ns);
                    }

                    // 2. 回收已完成的 TX 缓冲槽。
                    reclaim_tx();

                    uint32_t pending_tx_commits = 0;
                    uint32_t pending_rx_commits = 0;

                    // 3. 发出信令线程排队的回包（同端口复用模式下）。
                    if (config_.handle_signaling_mux && sig_tx_queue_ != nullptr) {
                        SignalPacketItem tx_sig{};
                        uint32_t drained = 0;
                        while (drained < 32 && sig_tx_queue_->try_pop(tx_sig)) {
                            queue_small_tx_deferred(tx_sig.endpoint, tx_sig.data, tx_sig.length, pending_tx_commits);
                            ++drained;
                        }
                    }

                    // 4. 批量取出已完成接收的 UDP 数据报（最多 128 个，绝不攒批等待）。
                    const ULONG rx_count = rio.RIODequeueCompletion(rx_cq, rx_results, kRioBatchSize);
                    if (rx_count > 0 && rx_count != RIO_CORRUPT_CQ) {
                        for (ULONG i = 0; i < rx_count; ++i) {
                            const uint32_t ridx = static_cast<uint32_t>(rx_results[i].RequestContext);
                            const ULONG nbytes = rx_results[i].BytesTransferred;
                            bool consumed_for_tx = false;

                            if (ridx < rio_total_bufs && rx_results[i].Status == 0 && nbytes > 0
                                && nbytes <= kRioBufStride) {
                                const size_t d_off = off_data + static_cast<size_t>(ridx) * kRioBufStride;
                                const size_t a_off = off_addr + static_cast<size_t>(ridx) * sizeof(SOCKADDR_INET);
                                const uint8_t *pkt = slab + d_off;
                                auto *sa = reinterpret_cast<SOCKADDR_INET *>(slab + a_off);
                                const pf::net::WireEndpoint src = sockaddr_to_wire(*sa);

                                if (config_.handle_signaling_mux && pkt[0] == pf::net::kWireSignalFrame) {
                                    if (sig_rx_queue_ != nullptr && nbytes <= kMaxSignalDatagramBytes) {
                                        SignalPacketItem item{};
                                        item.endpoint = src;
                                        item.length = static_cast<uint16_t>(nbytes);
                                        std::memcpy(item.data, pkt, nbytes);
                                        if (sig_rx_queue_->try_push(item)) {
                                            ++sig_routed_local;
                                        }
                                    }
                                } else {
                                    pf::net::WireEndpoint dst{};
                                    uint8_t reply[pf::net::kRelayBindAckSize];
                                    size_t reply_len = 0;
                                    const RelayAction act =
                                        table_.process_datagram(src, pkt, nbytes, now_ns, dst, reply, reply_len);
                                    if (act == RelayAction::forward_inplace) {
                                        // 热路径零拷贝原地转发：直接将当前 RX 槽提交给 RIOSendEx，并从空闲池补一个槽回 RX。
                                        if (free_bufs.empty() || tx_inflight >= rio_tx_depth) {
                                            reclaim_tx();
                                        }
                                        if (!free_bufs.empty() && tx_inflight < rio_tx_depth) {
                                            wire_to_sockaddr(dst, *sa);
                                            RIO_BUF d_buf{buf_id, static_cast<ULONG>(d_off), nbytes};
                                            RIO_BUF a_buf{buf_id, static_cast<ULONG>(a_off), sizeof(SOCKADDR_INET)};
                                            if (rio.RIOSendEx(rq, &d_buf, 1, nullptr, &a_buf, nullptr, nullptr,
                                                              RIO_MSG_DEFER,
                                                              reinterpret_cast<PVOID>(static_cast<uintptr_t>(ridx)))) {
                                                ++tx_inflight;
                                                ++pending_tx_commits;
                                                consumed_for_tx = true;
                                                const uint32_t next_rx = free_bufs.back();
                                                free_bufs.pop_back();
                                                post_rx_deferred(next_rx);
                                                ++pending_rx_commits;
                                            }
                                        }
                                    } else if (act == RelayAction::reply_small && reply_len > 0) {
                                        queue_small_tx_deferred(dst, reply, reply_len, pending_tx_commits);
                                    }
                                }
                            }
                            if (!consumed_for_tx && ridx < rio_total_bufs) {
                                post_rx_deferred(ridx);
                                ++pending_rx_commits;
                            }
                        }
                    }

                    if (pending_tx_commits > 0) {
                        rio.RIOSend(rq, nullptr, 0, RIO_MSG_COMMIT_ONLY, nullptr);
                    }
                    if (pending_rx_commits > 0) {
                        rio.RIOReceive(rq, nullptr, 0, RIO_MSG_COMMIT_ONLY, nullptr);
                    }

                    if (now_ns - last_sweep_ns >= 50'000'000ull) {
                        table_.sweep_expired(now_ns, 64);
                        last_sweep_ns = now_ns;
                    }
                    if (now_ns - last_stat_publish_ns >= 25'000'000ull
                        || (rx_count == 0 && pending_tx_commits == 0
                            && stat_pkts_fwd_.load(std::memory_order_relaxed) != table_.stats().packets_forwarded)) {
                        stat_sig_routed_.store(sig_routed_local, std::memory_order_relaxed);
                        publish_stats();
                        last_stat_publish_ns = now_ns;
                    }

                    // 有包就持续无等待高速排空；真正空闲时才挂 RIONotify + 事件等待实现 0% 空载 CPU。
                    if (rx_count == 0 && pending_tx_commits == 0) {
                        if (!rx_notify_armed) {
                            if (rio.RIONotify(rx_cq) == ERROR_SUCCESS) {
                                rx_notify_armed = true;
                            }
                        }
                        if (rx_notify_armed) {
                            const DWORD w = WaitForMultipleObjects(2, wait_handles, FALSE, 5);
                            if (w == WAIT_OBJECT_0) {
                                rx_notify_armed = false;
                            }
                        }
                    }
                }

                stat_sig_routed_.store(sig_routed_local, std::memory_order_relaxed);
                publish_stats();
                closesocket(sock);
                rio.RIOCloseCompletionQueue(rx_cq);
                rio.RIOCloseCompletionQueue(tx_cq);
                rio.RIODeregisterBuffer(buf_id);
                VirtualFree(slab, 0, MEM_RELEASE);
                CloseHandle(rx_event);
                return;
            }

            // RIO 资源创建失败：清理后降级为非阻塞标准 Winsock 批量轮询。
            if (tx_cq != RIO_INVALID_CQ) {
                rio.RIOCloseCompletionQueue(tx_cq);
            }
            if (rx_cq != RIO_INVALID_CQ) {
                rio.RIOCloseCompletionQueue(rx_cq);
            }
            if (rx_event != nullptr) {
                CloseHandle(rx_event);
            }
            if (buf_id != RIO_INVALID_BUFFERID) {
                rio.RIODeregisterBuffer(buf_id);
            }
            if (slab != nullptr) {
                VirtualFree(slab, 0, MEM_RELEASE);
            }
        }

        // 回退路径：非阻塞标准 Winsock 批量排空循环（兼容无 RIO 驱动环境）。
        u_long nb = 1;
        ioctlsocket(sock, FIONBIO, &nb);
        backend_name_ = "Windows-NonBlockingUDP";
        bound_port_.store(actual_port, std::memory_order_release);
        ready.set_value("");

        uint8_t buf[2048];
        uint64_t last_stat_ns = 0;
        uint64_t sig_routed_local = 0;

        while (!stop_.load(std::memory_order_acquire)) {
            const uint64_t now_ns = server_now_ns();
            SlotCommand cmd{};
            while (cmd_queue_.try_pop(cmd)) {
                table_.apply_command(cmd, now_ns);
            }
            if (config_.handle_signaling_mux && sig_tx_queue_ != nullptr) {
                SignalPacketItem tx_sig{};
                while (sig_tx_queue_->try_pop(tx_sig)) {
                    SOCKADDR_INET sa{};
                    wire_to_sockaddr(tx_sig.endpoint, sa);
                    sendto(sock, reinterpret_cast<const char *>(tx_sig.data), tx_sig.length, 0,
                           reinterpret_cast<const sockaddr *>(&sa.Ipv4), sizeof(sa.Ipv4));
                }
            }

            int drained = 0;
            for (; drained < static_cast<int>(kRioBatchSize); ++drained) {
                SOCKADDR_INET from_sa{};
                int from_len = sizeof(from_sa.Ipv4);
                const int n = recvfrom(sock, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                       reinterpret_cast<sockaddr *>(&from_sa.Ipv4), &from_len);
                if (n <= 0) {
                    break;
                }
                const pf::net::WireEndpoint src = sockaddr_to_wire(from_sa);
                if (config_.handle_signaling_mux && buf[0] == pf::net::kWireSignalFrame) {
                    if (sig_rx_queue_ != nullptr && static_cast<size_t>(n) <= kMaxSignalDatagramBytes) {
                        SignalPacketItem item{};
                        item.endpoint = src;
                        item.length = static_cast<uint16_t>(n);
                        std::memcpy(item.data, buf, static_cast<size_t>(n));
                        if (sig_rx_queue_->try_push(item)) {
                            ++sig_routed_local;
                        }
                    }
                    continue;
                }
                pf::net::WireEndpoint dst{};
                uint8_t reply[pf::net::kRelayBindAckSize];
                size_t reply_len = 0;
                const RelayAction act =
                    table_.process_datagram(src, buf, static_cast<size_t>(n), now_ns, dst, reply, reply_len);
                if (act == RelayAction::forward_inplace) {
                    SOCKADDR_INET dst_sa{};
                    wire_to_sockaddr(dst, dst_sa);
                    sendto(sock, reinterpret_cast<const char *>(buf), n, 0,
                           reinterpret_cast<const sockaddr *>(&dst_sa.Ipv4), sizeof(dst_sa.Ipv4));
                } else if (act == RelayAction::reply_small && reply_len > 0) {
                    SOCKADDR_INET dst_sa{};
                    wire_to_sockaddr(dst, dst_sa);
                    sendto(sock, reinterpret_cast<const char *>(reply), static_cast<int>(reply_len), 0,
                           reinterpret_cast<const sockaddr *>(&dst_sa.Ipv4), sizeof(dst_sa.Ipv4));
                }
            }
            if (now_ns - last_stat_ns >= 25'000'000ull
                || (drained == 0
                    && stat_pkts_fwd_.load(std::memory_order_relaxed) != table_.stats().packets_forwarded)) {
                table_.sweep_expired(now_ns, 64);
                stat_sig_routed_.store(sig_routed_local, std::memory_order_relaxed);
                publish_stats();
                last_stat_ns = now_ns;
            }
            if (drained == 0) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(sock, &rfds);
                timeval tv{0, 2000}; // 2 ms
                select(0, &rfds, nullptr, nullptr, &tv);
            }
        }
        stat_sig_routed_.store(sig_routed_local, std::memory_order_relaxed);
        publish_stats();
        closesocket(sock);
    });

    const std::string init_err = ready_future.get();
    if (!init_err.empty()) {
        error = init_err;
        stop();
        return false;
    }
    return true;
}

void RelayWorker::wake()
{
    if (platform_state_ != nullptr) {
        SetEvent(static_cast<WinWorkerState *>(platform_state_)->wake_event);
    }
}

void RelayWorker::stop()
{
    stop_.store(true, std::memory_order_release);
    wake();
    if (thread_.joinable()) {
        thread_.join();
    }
    if (platform_state_ != nullptr) {
        auto *st = static_cast<WinWorkerState *>(platform_state_);
        if (st->wake_event != nullptr) {
            CloseHandle(st->wake_event);
        }
        delete st;
        platform_state_ = nullptr;
    }
    table_ = RelaySlotTable{};
}

} // namespace pf::srv

#endif // _WIN32
