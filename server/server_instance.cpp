#include "server_instance.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace pf::srv {

namespace {

uint64_t now_ms_monotonic()
{
    return server_now_ns() / 1'000'000ull;
}

} // namespace

PlayfastServer::~PlayfastServer()
{
    stop();
}

bool PlayfastServer::start(const ServerConfig &config, std::string &error)
{
    stop();
    config_ = config;
    stop_.store(false, std::memory_order_release);

    if (!load_or_create_server_key(config_.data_dir, config_.reset_key, loaded_key_, error)) {
        return false;
    }
    if (!config_.suppress_startup_banner) {
        log_server_key_startup(loaded_key_);
    }

    uint32_t pub_ip_be = 0;
    if (!config_.public_relay_ip.empty()) {
        pf::net::WireEndpoint ep{};
        if (!pf::net::parse_wire_ipv4_literal(config_.public_relay_ip, 1, ep)) {
            error = "invalid --public-ip IPv4 address: " + config_.public_relay_ip;
            return false;
        }
        pub_ip_be = ep.addr_be;
    }

    const uint32_t max_slots = std::clamp<uint32_t>(config_.max_slots_per_worker, 64u, pf::net::kMaxSlotIndex + 1u);
    const uint32_t default_sig_depth = (max_slots <= 2048u) ? 256u : 2048u;
    const uint32_t sig_depth =
        std::clamp<uint32_t>(config_.signal_queue_depth != 0 ? config_.signal_queue_depth : default_sig_depth,
                             64u, 8192u);
    sig_rx_queue_.reset(sig_depth);
    sig_tx_queue_.reset(sig_depth);
    const bool single_port_mode = (config_.relay_base_port == 0);
    uint32_t requested_workers = std::clamp<uint32_t>(config_.workers != 0 ? config_.workers : 1u, 1u, 64u);

#if defined(_WIN32)
    // Windows Winsock 无单端口 SO_REUSEPORT 哈希分流：单端口模式下由 1 个 RIO 高速核独享端口，
    // 若用户显式传 --relay-port <base> 则自动启用多端口多核 RIO 池。
    if (single_port_mode && requested_workers > 1) {
        requested_workers = 1;
    }
#endif

    workers_.clear();
    alloc_states_.clear();
    rr_worker_ = 0;

    // 启动 Worker 池：
    //   - 单端口模式：Worker 0 绑定 config_.port（负责把 0x0E 信令包无锁送给 Signaling 线程，同时转发中继包）；
    //     Linux 多核单端口时 Worker 1..N-1 同绑 config_.port 并由内核 CBPF 按首字节与 slot_idx % N 分流。
    //   - 多端口模式（relay_base_port > 0）：Worker 0 绑定 config_.port（信令 + 中继），
    //     Worker 1..N-1 依次绑定 relay_base_port + (w - 1)。
    for (uint32_t w = 0; w < requested_workers; ++w) {
        RelayWorkerConfig wcfg{};
        wcfg.worker_id = w;
        wcfg.worker_count = requested_workers;
        wcfg.bind_ip = config_.bind_ip;
        wcfg.max_slots = max_slots;
        wcfg.slot_idle_timeout_sec = config_.slot_idle_timeout_sec;
        wcfg.socket_buf_bytes = config_.socket_buf_bytes;
        wcfg.rio_queue_depth = config_.rio_queue_depth;
        wcfg.handle_signaling_mux = (w == 0);
        wcfg.pin_cpu_index = (requested_workers > 1) ? static_cast<int>(w) : -1;

        if (w == 0) {
            wcfg.listen_port = config_.port;
        } else if (single_port_mode) {
            // Linux 单端口多核 SO_REUSEPORT：共享 Worker 0 实际绑定的端口（支持 port=0 随机分配）。
            wcfg.listen_port = workers_[0]->bound_port();
        } else {
            wcfg.listen_port = static_cast<uint16_t>(config_.relay_base_port + (w - 1u));
        }

#if defined(__linux__)
        wcfg.use_linux_reuseport_cbpf = single_port_mode && (requested_workers > 1);
#else
        wcfg.use_linux_reuseport_cbpf = false;
#endif

        auto worker = std::make_unique<RelayWorker>();
        if (!worker->start(wcfg, w == 0 ? &sig_rx_queue_ : nullptr, w == 0 ? &sig_tx_queue_ : nullptr, error)) {
            stop();
            return false;
        }
        workers_.push_back(std::move(worker));

        WorkerAllocState ast{};
        ast.next_slot = w; // 保证 Linux CBPF 单端口模式下 slot_idx % worker_count == w
        ast.generations.assign(max_slots, 0);
        alloc_states_.push_back(std::move(ast));
    }

    signaling_port_ = workers_[0]->bound_port();

    auto alloc_fn = [this](RelayAllocation &out) -> bool {
        return allocate_slot_internal(config_.max_session_kbps, out);
    };
    auto release_fn = [this](uint32_t worker_index, uint32_t slot_token24) {
        release_slot_internal(worker_index, slot_token24);
    };
    if (!signaling_.init(loaded_key_.auth_keys, config_.data_dir, pub_ip_be, std::move(alloc_fn), std::move(release_fn),
                         error)) {
        stop();
        return false;
    }

    // 独立信令后台线程：消费 sig_rx_queue_ 中的 0x0E 包，做 HMAC 黑洞鉴权、ECDSA 验签与写盘，绝不阻塞中继 Worker。
    sig_thread_ = std::thread([this] {
        auto send_sig = [this](const pf::net::WireEndpoint &to, const uint8_t *data, size_t len) {
            if (len == 0 || len > kMaxSignalDatagramBytes || workers_.empty()) {
                return;
            }
            SignalPacketItem item{};
            item.endpoint = to;
            item.length = static_cast<uint16_t>(len);
            std::memcpy(item.data, data, len);
            if (sig_tx_queue_.try_push(item)) {
                workers_[0]->wake();
            }
        };

        while (!stop_.load(std::memory_order_acquire)) {
            SignalPacketItem rx{};
            bool processed_any = false;
            const uint64_t now_ms = now_ms_monotonic();
            while (sig_rx_queue_.try_pop(rx)) {
                processed_any = true;
                signaling_.on_datagram(rx.endpoint, rx.data, rx.length, now_ms, send_sig);
            }
            signaling_.tick(now_ms);
            if (!processed_any) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    });

    return true;
}

void PlayfastServer::stop()
{
    stop_.store(true, std::memory_order_release);
    if (sig_thread_.joinable()) {
        sig_thread_.join();
    }
    for (auto &w : workers_) {
        if (w) {
            w->stop();
        }
    }
    workers_.clear();
    alloc_states_.clear();
    sig_rx_queue_.reset(0);
    sig_tx_queue_.reset(0);
    signaling_port_ = 0;
}

bool PlayfastServer::allocate_slot_internal(uint32_t max_kbps, RelayAllocation &out)
{
    if (workers_.empty()) {
        return false;
    }
    const uint32_t n = static_cast<uint32_t>(workers_.size());
    const uint32_t w = rr_worker_++ % n;
    WorkerAllocState &ast = alloc_states_[w];
    const uint32_t cap = static_cast<uint32_t>(ast.generations.size());
    if (cap == 0) {
        return false;
    }

    // 步进 n 保持 idx % n == w（与 Linux REUSEPORT_CBPF 严格对齐）。
    uint32_t idx = ast.next_slot;
    if (idx >= cap) {
        idx = w % cap;
    }
    ast.next_slot = idx + n;
    if (ast.next_slot >= cap) {
        ast.next_slot = w % cap;
    }

    uint8_t gen = static_cast<uint8_t>((ast.generations[idx] % pf::net::kMaxSlotGeneration) + 1u);
    ast.generations[idx] = gen;

    SlotCommand cmd{};
    cmd.type = SlotCmdType::activate;
    cmd.slot_index = idx;
    cmd.gen6 = gen;
    cmd.max_session_kbps = max_kbps;
    if (!pf::net::random_bytes_csprng(cmd.client_bind_key.data(), cmd.client_bind_key.size())
        || !pf::net::random_bytes_csprng(cmd.host_bind_key.data(), cmd.host_bind_key.size())) {
        return false;
    }
    if (!workers_[w]->enqueue_command(cmd)) {
        return false;
    }
    workers_[w]->wake();

    out.worker_index = w;
    out.relay_port = workers_[w]->bound_port();
    out.slot_token24 = pf::net::make_slot_token24(gen, idx);
    out.client_bind_key = cmd.client_bind_key;
    out.host_bind_key = cmd.host_bind_key;
    return true;
}

void PlayfastServer::release_slot_internal(uint32_t worker_index, uint32_t slot_token24)
{
    if (worker_index >= workers_.size()) {
        return;
    }
    SlotCommand cmd{};
    cmd.type = SlotCmdType::release;
    cmd.slot_index = pf::net::slot_token_index(slot_token24);
    cmd.gen6 = pf::net::slot_token_gen(slot_token24);
    workers_[worker_index]->enqueue_command(cmd);
    workers_[worker_index]->wake();
}

bool PlayfastServer::allocate_direct_bench_slot(uint32_t max_kbps, RelayAllocation &out)
{
    return allocate_slot_internal(max_kbps, out);
}

ServerStatsSnapshot PlayfastServer::snapshot_stats() const
{
    ServerStatsSnapshot s{};
    s.signaling = signaling_.stats();
    s.signaling_port = signaling_port_;
    s.key_id_hex = loaded_key_.auth_keys.key_id_hex;
    for (const auto &w : workers_) {
        if (!w) {
            continue;
        }
        if (s.io_backend.empty()) {
            s.io_backend = w->io_backend_name();
        }
        s.relay_ports.push_back(w->bound_port());
        const RelayWorkerStats ws = w->snapshot_stats();
        s.relay.packets_forwarded += ws.packets_forwarded;
        s.relay.bytes_forwarded += ws.bytes_forwarded;
        s.relay.packets_dropped_unauth += ws.packets_dropped_unauth;
        s.relay.packets_dropped_ratelimit += ws.packets_dropped_ratelimit;
        s.relay.bind_requests_ok += ws.bind_requests_ok;
        s.relay.bind_requests_rejected += ws.bind_requests_rejected;
        s.relay.signal_packets_routed += ws.signal_packets_routed;
        s.relay.slots_active += ws.slots_active;
        s.relay.slots_expired += ws.slots_expired;
    }
    return s;
}

} // namespace pf::srv
