// Linux 高性能中继 Worker 后端：SO_REUSEPORT + 免特权 SO_ATTACH_REUSEPORT_CBPF 内核按首字节/槽位路由
// + epoll + recvmmsg(..., MSG_DONTWAIT) 零攒批延迟批量捞空 + 零拷贝 sendmmsg 批量发送。
#if !defined(_WIN32)

#include "relay_worker.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__linux__)
#  include <linux/filter.h>
#  include <sched.h>
#  include <sys/epoll.h>
#  include <sys/eventfd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <future>
#include <vector>

namespace pf::srv {

namespace {

constexpr size_t kLinuxBatchSize = 64;
constexpr size_t kLinuxBufStride = 2048;

pf::net::WireEndpoint sockaddr_to_wire(const sockaddr_in &sa)
{
    pf::net::WireEndpoint ep{};
    ep.addr_be = ntohl(sa.sin_addr.s_addr);
    ep.port_be = ntohs(sa.sin_port);
    return ep;
}

void wire_to_sockaddr(const pf::net::WireEndpoint &ep, sockaddr_in &out)
{
    std::memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_addr.s_addr = htonl(ep.addr_be);
    out.sin_port = htons(ep.port_be);
}

struct LinuxWorkerState {
    int wake_fd = -1;
};

#if defined(__linux__) && defined(SO_ATTACH_REUSEPORT_CBPF)
// 在内核态免 root 挂接经典 BPF 过滤程序：
//   - 若 UDP 负载首字节 == 0x0E（信令），或数据包长度 < 4：返回 0（投递至第一个注册的信令 socket 0）；
//   - 若首字节 == 0x08 或 0x09（4B 中继数据）：读取 bytes[1..3] & 0x3FFFF，按 % worker_count + 1 投递至对应中继 Worker；
//   - 若首字节 == 0x0A（28B RelayBind）：读取 bytes[4..6] & 0x3FFFF，按 % worker_count + 1 投递至对应中继 Worker。
bool attach_single_port_cbpf(int fd, uint32_t worker_count)
{
    if (worker_count == 0) {
        return false;
    }
    // SKF_AD_OFF + SKF_AD_PAY_OFFSET 可不依赖 IP/UDP 头长度；对于 UDP socket，cBPF offset 0 即 UDP 载荷第 0 字节！
    std::vector<sock_filter> prog = {
        // [0] A = pkt[0]
        BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 0),
        // [1] if A == 0x0E -> goto ret_sig (11)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pf::net::kWireSignalFrame, 9, 0),
        // [2] if A == 0x08 -> goto relay_data (5)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pf::net::kWireRelayC2H, 2, 0),
        // [3] if A == 0x09 -> goto relay_data (5)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pf::net::kWireRelayH2C, 1, 0),
        // [4] if A == 0x0A -> goto relay_bind (7), else ret_sig (11)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pf::net::kWireRelayBind, 2, 6),

        // [5] relay_data: A = u32_be(pkt[0..3]) & 0x3FFFF
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 0),
        // [6] goto route_slot (8)
        BPF_JUMP(BPF_JMP | BPF_JA, 1, 0, 0),

        // [7] relay_bind: A = u32_be(pkt[3..6]) & 0x3FFFF (bytes[4..6] are low 24 bits)
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 3),

        // [8] route_slot: A &= 0x3FFFF
        BPF_STMT(BPF_ALU | BPF_AND | BPF_K, pf::net::kMaxSlotIndex),
        // [9] A %= worker_count
        BPF_STMT(BPF_ALU | BPF_MOD | BPF_K, worker_count),
        // [10] ret A (Worker 0..N-1; 若信令独占 socket 0，上层可按偏移调整)
        BPF_STMT(BPF_RET | BPF_A, 0),

        // [11] ret_sig: return 0 (worker 0 负责把 0x0E 路由给信令线程，零阻塞)
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    sock_fprog fprog{};
    fprog.len = static_cast<unsigned short>(prog.size());
    fprog.filter = prog.data();
    return setsockopt(fd, SOL_SOCKET, SO_ATTACH_REUSEPORT_CBPF, &fprog, sizeof(fprog)) == 0;
}
#endif

} // namespace

bool RelayWorker::start(const RelayWorkerConfig &config, DynamicSpscRing<SignalPacketItem> *sig_rx_queue,
                        DynamicSpscRing<SignalPacketItem> *sig_tx_queue, std::string &error)
{
    stop();
    config_ = config;
    table_ = RelaySlotTable(config.max_slots, config.slot_idle_timeout_sec);
    sig_rx_queue_ = sig_rx_queue;
    sig_tx_queue_ = sig_tx_queue;
    stop_.store(false, std::memory_order_release);
    bound_port_.store(0, std::memory_order_release);

    auto *st = new LinuxWorkerState();
#if defined(__linux__)
    st->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#endif
    platform_state_ = st;

    std::promise<std::string> ready_promise;
    std::future<std::string> ready_future = ready_promise.get_future();

    thread_ = std::thread([this, ready = std::move(ready_promise)]() mutable {
#if defined(__linux__)
        if (config_.pin_cpu_index >= 0) {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(static_cast<size_t>(config_.pin_cpu_index), &set);
            pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
        }
#endif
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
        if (fd < 0) {
            ready.set_value("socket(AF_INET, SOCK_DGRAM) failed");
            return;
        }
        const int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#if defined(SO_REUSEPORT)
        if (config_.use_linux_reuseport_cbpf) {
            setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
        }
#endif
        const uint32_t default_sock_buf =
            (config_.max_slots <= 2048u) ? (4u * 1024u * 1024u) : (8u * 1024u * 1024u);
        const int buf_bytes = static_cast<int>(std::clamp<uint32_t>(
            config_.socket_buf_bytes != 0 ? config_.socket_buf_bytes : default_sock_buf, 256u * 1024u,
            64u * 1024u * 1024u));
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_bytes, sizeof(buf_bytes));
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_bytes, sizeof(buf_bytes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(config_.listen_port);
        if (config_.bind_ip.empty() || config_.bind_ip == "0.0.0.0") {
            addr.sin_addr.s_addr = INADDR_ANY;
        } else if (inet_pton(AF_INET, config_.bind_ip.c_str(), &addr.sin_addr) != 1) {
            close(fd);
            ready.set_value("invalid IPv4 bind address: " + config_.bind_ip);
            return;
        }
        if (bind(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            const int err = errno;
            close(fd);
            ready.set_value("bind failed: errno " + std::to_string(err));
            return;
        }
#if defined(__linux__) && defined(SO_ATTACH_REUSEPORT_CBPF)
        if (config_.use_linux_reuseport_cbpf && config_.worker_id == 0 && config_.worker_count > 1) {
            attach_single_port_cbpf(fd, config_.worker_count);
        }
#endif
        socklen_t addr_len = sizeof(addr);
        if (getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &addr_len) != 0) {
            close(fd);
            ready.set_value("getsockname failed");
            return;
        }
        bound_port_.store(ntohs(addr.sin_port), std::memory_order_release);

#if defined(__linux__)
        backend_name_ = config_.use_linux_reuseport_cbpf ? "Linux-REUSEPORT-CBPF-recvmmsg" : "Linux-epoll-recvmmsg";
        const int epfd = epoll_create1(EPOLL_CLOEXEC);
        auto *state = static_cast<LinuxWorkerState *>(platform_state_);
        if (epfd >= 0) {
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = fd;
            epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
            if (state->wake_fd >= 0) {
                epoll_event wev{};
                wev.events = EPOLLIN;
                wev.data.fd = state->wake_fd;
                epoll_ctl(epfd, EPOLL_CTL_ADD, state->wake_fd, &wev);
            }
        }
        ready.set_value("");

        // 预分配静态收发缓冲环，转发时 TX 直接指向 RX 原地缓冲区（零拷贝、零 malloc）。
        std::vector<uint8_t> rx_arena(kLinuxBatchSize * kLinuxBufStride);
        std::vector<uint8_t> aux_arena(kLinuxBatchSize * kLinuxBufStride);
        sockaddr_in rx_addrs[kLinuxBatchSize]{};
        sockaddr_in tx_addrs[kLinuxBatchSize]{};
        iovec rx_iov[kLinuxBatchSize]{};
        iovec tx_iov[kLinuxBatchSize]{};
        mmsghdr rx_msgs[kLinuxBatchSize]{};
        mmsghdr tx_msgs[kLinuxBatchSize]{};

        for (size_t i = 0; i < kLinuxBatchSize; ++i) {
            rx_iov[i].iov_base = rx_arena.data() + i * kLinuxBufStride;
            rx_iov[i].iov_len = kLinuxBufStride;
            rx_msgs[i].msg_hdr.msg_name = &rx_addrs[i];
            rx_msgs[i].msg_hdr.msg_namelen = sizeof(sockaddr_in);
            rx_msgs[i].msg_hdr.msg_iov = &rx_iov[i];
            rx_msgs[i].msg_hdr.msg_iovlen = 1;
        }

        uint64_t last_stat_ns = 0;
        uint64_t last_sweep_ns = 0;
        uint64_t sig_routed_local = 0;

        while (!stop_.load(std::memory_order_acquire)) {
            const uint64_t now_ns = server_now_ns();
            SlotCommand cmd{};
            while (cmd_queue_.try_pop(cmd)) {
                table_.apply_command(cmd, now_ns);
            }

            size_t tx_count = 0;
            size_t aux_used = 0;

            if (config_.handle_signaling_mux && sig_tx_queue_ != nullptr) {
                SignalPacketItem tx_sig{};
                while (tx_count < kLinuxBatchSize && aux_used < kLinuxBatchSize && sig_tx_queue_->try_pop(tx_sig)) {
                    uint8_t *dst_buf = aux_arena.data() + aux_used * kLinuxBufStride;
                    std::memcpy(dst_buf, tx_sig.data, tx_sig.length);
                    wire_to_sockaddr(tx_sig.endpoint, tx_addrs[tx_count]);
                    tx_iov[tx_count].iov_base = dst_buf;
                    tx_iov[tx_count].iov_len = tx_sig.length;
                    std::memset(&tx_msgs[tx_count], 0, sizeof(mmsghdr));
                    tx_msgs[tx_count].msg_hdr.msg_name = &tx_addrs[tx_count];
                    tx_msgs[tx_count].msg_hdr.msg_namelen = sizeof(sockaddr_in);
                    tx_msgs[tx_count].msg_hdr.msg_iov = &tx_iov[tx_count];
                    tx_msgs[tx_count].msg_hdr.msg_iovlen = 1;
                    ++tx_count;
                    ++aux_used;
                }
            }

            for (size_t i = 0; i < kLinuxBatchSize; ++i) {
                rx_msgs[i].msg_hdr.msg_namelen = sizeof(sockaddr_in);
            }
            const int n = recvmmsg(fd, rx_msgs, static_cast<unsigned int>(kLinuxBatchSize), MSG_DONTWAIT, nullptr);
            if (n > 0) {
                for (int i = 0; i < n; ++i) {
                    const size_t len = rx_msgs[i].msg_len;
                    uint8_t *pkt = rx_arena.data() + static_cast<size_t>(i) * kLinuxBufStride;
                    const pf::net::WireEndpoint src = sockaddr_to_wire(rx_addrs[i]);
                    if (len == 0) {
                        continue;
                    }
                    if (config_.handle_signaling_mux && pkt[0] == pf::net::kWireSignalFrame) {
                        if (sig_rx_queue_ != nullptr && len <= kMaxSignalDatagramBytes) {
                            SignalPacketItem item{};
                            item.endpoint = src;
                            item.length = static_cast<uint16_t>(len);
                            std::memcpy(item.data, pkt, len);
                            if (sig_rx_queue_->try_push(item)) {
                                ++sig_routed_local;
                            }
                        }
                        continue;
                    }

                    pf::net::WireEndpoint dst{};
                    uint8_t reply[pf::net::kRelayBindAckSize];
                    size_t reply_len = 0;
                    const RelayAction act = table_.process_datagram(src, pkt, len, now_ns, dst, reply, reply_len);
                    if (act == RelayAction::forward_inplace && tx_count < kLinuxBatchSize) {
                        // 零拷贝：TX iovec 直接引用 rx_arena 原地指针！
                        wire_to_sockaddr(dst, tx_addrs[tx_count]);
                        tx_iov[tx_count].iov_base = pkt;
                        tx_iov[tx_count].iov_len = len;
                        std::memset(&tx_msgs[tx_count], 0, sizeof(mmsghdr));
                        tx_msgs[tx_count].msg_hdr.msg_name = &tx_addrs[tx_count];
                        tx_msgs[tx_count].msg_hdr.msg_namelen = sizeof(sockaddr_in);
                        tx_msgs[tx_count].msg_hdr.msg_iov = &tx_iov[tx_count];
                        tx_msgs[tx_count].msg_hdr.msg_iovlen = 1;
                        ++tx_count;
                    } else if (act == RelayAction::reply_small && reply_len > 0 && tx_count < kLinuxBatchSize
                               && aux_used < kLinuxBatchSize) {
                        uint8_t *dst_buf = aux_arena.data() + aux_used * kLinuxBufStride;
                        std::memcpy(dst_buf, reply, reply_len);
                        wire_to_sockaddr(dst, tx_addrs[tx_count]);
                        tx_iov[tx_count].iov_base = dst_buf;
                        tx_iov[tx_count].iov_len = reply_len;
                        std::memset(&tx_msgs[tx_count], 0, sizeof(mmsghdr));
                        tx_msgs[tx_count].msg_hdr.msg_name = &tx_addrs[tx_count];
                        tx_msgs[tx_count].msg_hdr.msg_namelen = sizeof(sockaddr_in);
                        tx_msgs[tx_count].msg_hdr.msg_iov = &tx_iov[tx_count];
                        tx_msgs[tx_count].msg_hdr.msg_iovlen = 1;
                        ++tx_count;
                        ++aux_used;
                    }
                }
            }

            if (tx_count > 0) {
                sendmmsg(fd, tx_msgs, static_cast<unsigned int>(tx_count), MSG_DONTWAIT);
            }

            if (now_ns - last_sweep_ns >= 50'000'000ull) {
                table_.sweep_expired(now_ns, 64);
                last_sweep_ns = now_ns;
            }
            if (now_ns - last_stat_ns >= 25'000'000ull
                || (n <= 0 && tx_count == 0
                    && stat_pkts_fwd_.load(std::memory_order_relaxed) != table_.stats().packets_forwarded)) {
                const RelayWorkerStats &s = table_.stats();
                stat_pkts_fwd_.store(s.packets_forwarded, std::memory_order_relaxed);
                stat_bytes_fwd_.store(s.bytes_forwarded, std::memory_order_relaxed);
                stat_drop_unauth_.store(s.packets_dropped_unauth, std::memory_order_relaxed);
                stat_drop_rate_.store(s.packets_dropped_ratelimit, std::memory_order_relaxed);
                stat_bind_ok_.store(s.bind_requests_ok, std::memory_order_relaxed);
                stat_bind_rej_.store(s.bind_requests_rejected, std::memory_order_relaxed);
                stat_sig_routed_.store(sig_routed_local, std::memory_order_relaxed);
                stat_slots_active_.store(s.slots_active, std::memory_order_relaxed);
                last_stat_ns = now_ns;
            }

            if (n <= 0 && tx_count == 0 && epfd >= 0) {
                epoll_event events[2];
                const int nev = epoll_wait(epfd, events, 2, 5);
                for (int e = 0; e < nev; ++e) {
                    if (events[e].data.fd == state->wake_fd) {
                        uint64_t val = 0;
                        (void)read(state->wake_fd, &val, sizeof(val));
                    }
                }
            }
        }
        if (epfd >= 0) {
            close(epfd);
        }
#else
        backend_name_ = "POSIX-UDP";
        ready.set_value("");
        while (!stop_.load(std::memory_order_acquire)) {
            usleep(2000);
        }
#endif
        close(fd);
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
#if defined(__linux__)
    if (platform_state_ != nullptr) {
        auto *st = static_cast<LinuxWorkerState *>(platform_state_);
        if (st->wake_fd >= 0) {
            const uint64_t one = 1;
            (void)write(st->wake_fd, &one, sizeof(one));
        }
    }
#endif
}

void RelayWorker::stop()
{
    stop_.store(true, std::memory_order_release);
    wake();
    if (thread_.joinable()) {
        thread_.join();
    }
    if (platform_state_ != nullptr) {
        auto *st = static_cast<LinuxWorkerState *>(platform_state_);
#if defined(__linux__)
        if (st->wake_fd >= 0) {
            close(st->wake_fd);
        }
#endif
        delete st;
        platform_state_ = nullptr;
    }
    table_ = RelaySlotTable{};
}

} // namespace pf::srv

#endif // !_WIN32
