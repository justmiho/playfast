// 高性能 Shared-Nothing 中继工作核（Thread-per-Core）：
//   - 每个 Worker 线程独占一张定长 RelaySlot 数组、独占本核 UDP socket 与预分配收发缓冲环，
//     转发热路径 0 锁、0 malloc、0 密码学运算、0 跨核拷贝；
//   - 支持单端口合一模式（同端口收到 0x0E 信令包时通过无锁 SPSC 队列交给后台信令线程处理，绝不阻塞中继热路径）；
//   - 平台原生批量引擎：Linux 采用 SO_REUSEPORT + 免特权 CBPF + epoll + recvmmsg/sendmmsg；
//     Windows 采用原生 Winsock Registered I/O (RIO) 锁页批量队列（并带非阻塞批量回退）。
#pragma once

#include "net/wan_protocol.h"
#include "spsc_ring.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace pf::srv {

constexpr size_t kMaxSignalDatagramBytes = 1200;

struct SignalPacketItem {
    pf::net::WireEndpoint endpoint{};
    uint16_t length = 0;
    uint8_t data[kMaxSignalDatagramBytes]{};
};

enum class SlotCmdType : uint8_t {
    activate = 1,
    release = 2,
};

struct SlotCommand {
    SlotCmdType type = SlotCmdType::activate;
    uint32_t slot_index = 0; // Worker 私有数组下标或全局槽位号（按配置映射）
    uint8_t gen6 = 1;
    uint32_t max_session_kbps = 20000;
    std::array<uint8_t, 16> client_bind_key{};
    std::array<uint8_t, 16> host_bind_key{};
};

struct RelayWorkerStats {
    uint64_t packets_forwarded = 0;
    uint64_t bytes_forwarded = 0;
    uint64_t packets_dropped_unauth = 0;
    uint64_t packets_dropped_ratelimit = 0;
    uint64_t bind_requests_ok = 0;
    uint64_t bind_requests_rejected = 0;
    uint64_t signal_packets_routed = 0;
    uint64_t signal_packets_dropped_full = 0;
    uint64_t slots_active = 0;
    uint64_t slots_expired = 0;
};

struct RelayWorkerConfig {
    uint32_t worker_id = 0;
    uint32_t worker_count = 1;
    std::string bind_ip = "0.0.0.0";
    uint16_t listen_port = pf::net::kDefaultServerPort;
    uint32_t max_slots = 16384;
    uint32_t slot_idle_timeout_sec = 60;
    // 0 = 按 max_slots 自动选择（max_slots <= 2048 用轻量档 4 MiB / RIO 256 槽；否则 Windows 32 MiB / RIO 1024 槽，Linux 8 MiB）。
    uint32_t socket_buf_bytes = 0;
    uint32_t rio_queue_depth = 0;
    // true = 同端口复用模式（将收到的 0x0E 信令包转发给 sig_rx_queue，并从 sig_tx_queue 发回响应）；
    // Linux SO_REUSEPORT+CBPF 下 0x0E 由内核直接投递给独立信令 socket，此处设 false。
    bool handle_signaling_mux = false;
    bool use_linux_reuseport_cbpf = false;
    int pin_cpu_index = -1; // >= 0 时绑核
};

// 单端口中继/信令数据包处理动作（由 RelaySlotTable 同步决策，再由 RIO / recvmmsg 引擎批量提交发送）。
enum class RelayAction : uint8_t {
    drop = 0,          // 静默丢弃（0 字节回复）
    forward_inplace,   // 原地转发收到的缓冲区至 out_dst（0 拷贝、0 改字节）
    reply_small,       // 回复小控制包（如 12B RelayBindAck）至 out_dst
    queued_signaling,  // 0x0E 包已入队交给后台信令线程
};

// Worker 私有零锁槽位表（纯逻辑，方便在单元测试和两种 OS 引擎之间复用）。
class RelaySlotTable {
public:
    RelaySlotTable() = default;
    explicit RelaySlotTable(uint32_t max_slots, uint32_t idle_timeout_sec = 60);

    void apply_command(const SlotCommand &cmd, uint64_t now_ns);

    RelayAction process_datagram(const pf::net::WireEndpoint &src, const uint8_t *data, size_t size, uint64_t now_ns,
                                 pf::net::WireEndpoint &out_dst, uint8_t out_reply[pf::net::kRelayBindAckSize],
                                 size_t &out_reply_len);

    // 增量超时清理（每次只扫 stride 个槽位，O(1) 无毛刺）。
    void sweep_expired(uint64_t now_ns, uint32_t stride = 64);

    const RelayWorkerStats &stats() const { return stats_; }

private:
    struct SideState {
        std::array<uint8_t, 16> bind_key{};
        pf::net::WireEndpoint endpoint{};
        uint16_t last_bind_seq = 0;
        bool bound = false;
    };

    struct RelaySlot {
        bool active = false;
        uint8_t gen6 = 0;
        uint32_t max_kbps = 0;
        uint64_t last_activity_ns = 0;
        uint64_t last_refill_ns = 0;
        uint64_t byte_tokens = 0;
        uint64_t max_burst_bytes = 0;
        SideState side[2]{}; // 0 = Client, 1 = Host
    };

    std::vector<RelaySlot> slots_;
    uint64_t idle_timeout_ns_ = 60'000'000'000ull;
    uint32_t sweep_cursor_ = 0;
    RelayWorkerStats stats_{};
};

// 单调纳秒时钟（跨平台，无系统调用回退开销）。
uint64_t server_now_ns();

class RelayWorker {
public:
    RelayWorker();
    ~RelayWorker();
    RelayWorker(const RelayWorker &) = delete;
    RelayWorker &operator=(const RelayWorker &) = delete;

    // 启动 Worker 线程并绑定端口；成功返回 true，bound_port() 为实际监听端口（支持传 0 让系统分配）。
    bool start(const RelayWorkerConfig &config, DynamicSpscRing<SignalPacketItem> *sig_rx_queue,
               DynamicSpscRing<SignalPacketItem> *sig_tx_queue, std::string &error);
    void stop();

    // 信令线程调用：向本 Worker 投递槽位激活/释放指令（无锁）。
    bool enqueue_command(const SlotCommand &cmd) { return cmd_queue_.try_push(cmd); }

    // 唤醒阻塞在 epoll / WaitForSingleObject 上的 Worker 线程（如信令回包就绪）。
    void wake();

    uint16_t bound_port() const { return bound_port_.load(std::memory_order_acquire); }
    const char *io_backend_name() const { return backend_name_; }
    RelayWorkerStats snapshot_stats() const;

private:
    void run_platform_loop();

    RelayWorkerConfig config_{};
    RelaySlotTable table_;
    SpscRing<SlotCommand, 4096> cmd_queue_;
    DynamicSpscRing<SignalPacketItem> *sig_rx_queue_ = nullptr;
    DynamicSpscRing<SignalPacketItem> *sig_tx_queue_ = nullptr;

    std::atomic<bool> stop_{false};
    std::atomic<uint16_t> bound_port_{0};
    const char *backend_name_ = "unknown";

    // 供监控线程无锁读取的快照计数。
    std::atomic<uint64_t> stat_pkts_fwd_{0};
    std::atomic<uint64_t> stat_bytes_fwd_{0};
    std::atomic<uint64_t> stat_drop_unauth_{0};
    std::atomic<uint64_t> stat_drop_rate_{0};
    std::atomic<uint64_t> stat_bind_ok_{0};
    std::atomic<uint64_t> stat_bind_rej_{0};
    std::atomic<uint64_t> stat_sig_routed_{0};
    std::atomic<uint64_t> stat_slots_active_{0};

    void *platform_state_ = nullptr; // 平台私有句柄（Windows Event / Linux eventfd + socket）
    std::thread thread_;
};

} // namespace pf::srv
