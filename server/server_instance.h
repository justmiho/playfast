// playfast-server 顶层实例封装（同时供独立可执行文件 playfast-server 与自动化 E2E/压测程序使用）。
#pragma once

#include "auth_store.h"
#include "http_admin_server.h"
#include "relay_worker.h"
#include "server_key.h"
#include "signaling_service.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pf::srv {

struct ServerConfig {
    std::string bind_ip = "0.0.0.0";
    uint16_t port = pf::net::kDefaultServerPort; // UDP 信令/中继端口（默认 36881，0 = 随机）
    uint16_t http_port = 36882;                  // 纯 HTTP 门户与 API 端口（供 Caddy 等反代接入；port == 0 时自动随机）
    std::string http_bind_ip = "127.0.0.1";      // 默认仅监听本机回环供反代接入；可由 --http-bind 覆盖
    uint16_t relay_base_port = 0;                // 可选：0 = 与 --port 同单端口复用；>0 = Windows 多核独立中继端口池起始端口
    uint32_t workers = 1;                        // 中继 Worker 线程数
    uint32_t max_slots_per_worker = 16384;
    uint32_t max_session_kbps = 20000;           // 全局默认单会话中继限速（kbps，0 = 不限速）
    uint32_t slot_idle_timeout_sec = 60;
    uint32_t socket_buf_bytes = 0;
    uint32_t rio_queue_depth = 0;
    uint32_t signal_queue_depth = 0;
    std::string data_dir = "data";
    std::string public_relay_ip;                 // 可选公网 IP 覆盖
    bool reset_admin_password = false;           // --reset-admin-password：重置 admin 密码并单次打印
    std::string admin_password_override;         // 可选初始/重置管理员密码（如环境变量 PF_ADMIN_PASSWORD）
    bool reset_key = false;                      // 兼容内部 server.key 轮换
    bool allow_legacy_server_key = true;         // 允许凭本地 server.key 走 v2 信令（供底层协议/E2E 回归测试使用）
    bool suppress_startup_banner = false;        // 仅自动化测试内部静默时使用
};

struct ServerStatsSnapshot {
    SignalingStats signaling{};
    RelayWorkerStats relay{};
    uint16_t signaling_port = 0;
    uint16_t http_port = 0;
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
    uint16_t http_port() const { return http_server_.bound_port(); }
    uint16_t https_port() const { return http_server_.bound_port(); }
    const LoadedServerKey &loaded_key() const { return loaded_key_; }
    const BootstrapAdminInfo &bootstrap_admin() const { return bootstrap_admin_; }
    AuthStore &auth_store() { return auth_store_; }
    const AuthStore &auth_store() const { return auth_store_; }
    ServerStatsSnapshot snapshot_stats() const;

    bool allocate_direct_bench_slot(uint32_t max_kbps, RelayAllocation &out);

private:
    bool allocate_slot_internal(uint32_t max_kbps, RelayAllocation &out);
    void release_slot_internal(uint32_t worker_index, uint32_t slot_token24);

    ServerConfig config_{};
    LoadedServerKey loaded_key_{};
    BootstrapAdminInfo bootstrap_admin_{};
    uint16_t signaling_port_ = 0;

    AuthStore auth_store_;
    HttpAdminServer http_server_;

    std::vector<std::unique_ptr<RelayWorker>> workers_;
    DynamicSpscRing<SignalPacketItem> sig_rx_queue_;
    DynamicSpscRing<SignalPacketItem> sig_tx_queue_;
    SignalingService signaling_;

    std::mutex slot_cmd_mu_;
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
