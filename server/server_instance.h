// playfast-server 顶层实例封装（同时供独立可执行文件 playfast-server 与自动化 E2E/压测程序使用）。
#pragma once

#include "relay_worker.h"
#include "server_key.h"
#include "signaling_service.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace pf::srv {

struct ServerConfig {
    std::string bind_ip = "0.0.0.0";
    uint16_t port = pf::net::kDefaultServerPort; // 默认单端口（信令 + 中继复用，支持 --port / -p 自定义，0=随机端口）
    uint16_t relay_base_port = 0;                // 可选：0 = 与 --port 同单端口复用；>0 = Windows 多核独立中继端口池起始端口
    uint32_t workers = 1;                        // 中继 Worker 线程数（Linux 单端口 CBPF 或多端口模式下可设为多核）
    uint32_t max_slots_per_worker = 16384;
    uint32_t max_session_kbps = 20000;           // 单会话中继限速（kbps，0 = 不限速）
    uint32_t slot_idle_timeout_sec = 60;
    uint32_t socket_buf_bytes = 0;               // 0 = 按 max_slots 自动选择（轻量档 4 MiB，高并发档 Windows 32 MiB / Linux 8 MiB）
    uint32_t rio_queue_depth = 0;                // 0 = 按 max_slots 自动选择（轻量档 256，高并发档 1024）
    uint32_t signal_queue_depth = 0;             // 0 = 按 max_slots 自动选择（轻量档 256，高并发档 2048）
    std::string data_dir = "data";
    std::string public_relay_ip;                 // 可选公网 IP 覆盖；空串表示下发 0.0.0.0 让客户端自动沿用所连服务器 IP
    bool reset_key = false;                      // --reset-key：重置 server.key 并再次打印
    bool suppress_startup_banner = false;        // 仅自动化测试内部静默时使用
};

struct ServerStatsSnapshot {
    SignalingStats signaling{};
    RelayWorkerStats relay{};
    uint16_t signaling_port = 0;
    std::vector<uint16_t> relay_ports;
    std::string io_backend;
    std::string key_id_hex;
};

class PlayfastServer {
public:
    PlayfastServer() = default;
    ~PlayfastServer();
    PlayfastServer(const PlayfastServer &) = delete;
    PlayfastServer &operator=(const PlayfastServer &) = delete;

    bool start(const ServerConfig &config, std::string &error);
    void stop();

    uint16_t port() const { return signaling_port_; }
    const LoadedServerKey &loaded_key() const { return loaded_key_; }
    ServerStatsSnapshot snapshot_stats() const;

    // 仅供压测工具直接注入一个中继槽位（跳过信令往返以测纯中继转发 PPS/延迟极限）。
    bool allocate_direct_bench_slot(uint32_t max_kbps, RelayAllocation &out);

private:
    bool allocate_slot_internal(uint32_t max_kbps, RelayAllocation &out);
    void release_slot_internal(uint32_t worker_index, uint32_t slot_token24);

    ServerConfig config_{};
    LoadedServerKey loaded_key_{};
    uint16_t signaling_port_ = 0;

    std::vector<std::unique_ptr<RelayWorker>> workers_;
    DynamicSpscRing<SignalPacketItem> sig_rx_queue_;
    DynamicSpscRing<SignalPacketItem> sig_tx_queue_;
    SignalingService signaling_;

    // 槽位分配状态（受单线程 Signaling 或压测调用保护）。
    struct WorkerAllocState {
        uint32_t next_slot = 0;
        std::vector<uint8_t> generations;
    };
    std::vector<WorkerAllocState> alloc_states_;
    uint32_t rr_worker_ = 0;

    std::atomic<bool> stop_{false};
    std::thread sig_thread_;
};

} // namespace pf::srv
