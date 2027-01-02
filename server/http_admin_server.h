// playfast-server 纯净 HTTP/1.1 账密/设备 API 与内嵌统一网页门户服务器。
//
// 架构职责边界：
//   - 公网 HTTPS 证书签发与续期统一交由前置网关（如 Caddy / Cloudflare，监听 443 -> 反代 127.0.0.1:36882）；
//   - playfast-server 自身仅专注高性能 UDP 信令/4B 零拷贝中继 (:36881) 与轻量纯 HTTP API/网页后端 (:36882)。
#pragma once

#include "auth_store.h"
#include "signaling_service.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace pf::srv {

struct HttpServerLiveStats {
    uint16_t udp_port = 0;
    std::string io_backend;
    uint64_t hosts_online = 0;
    uint64_t relay_slots_active = 0;
    uint64_t connect_grants = 0;
    uint64_t silent_auth_drops = 0;
    uint64_t relay_packets_forwarded = 0;
    uint64_t relay_bytes_forwarded = 0;
};

struct HttpAdminServerConfig {
    std::string bind_ip = "127.0.0.1";
    uint16_t port = 36882; // 0 = 系统自动分配空闲 TCP 端口
    std::string server_version = "0.1.1";
};

class HttpAdminServer {
public:
    using StatsSnapshotFn = std::function<HttpServerLiveStats()>;

    HttpAdminServer() = default;
    ~HttpAdminServer();
    HttpAdminServer(const HttpAdminServer &) = delete;
    HttpAdminServer &operator=(const HttpAdminServer &) = delete;

    bool start(const HttpAdminServerConfig &cfg, AuthStore *auth_store, SignalingService *signaling,
               StatsSnapshotFn stats_fn, std::string &error);
    void stop();

    uint16_t bound_port() const { return bound_port_.load(std::memory_order_acquire); }

private:
    void accept_loop();
    void handle_client_socket(intptr_t raw_sock, std::string peer_ip);

    HttpAdminServerConfig cfg_{};
    AuthStore *auth_store_ = nullptr;
    SignalingService *signaling_ = nullptr;
    StatsSnapshotFn stats_fn_;

    intptr_t listen_sock_ = -1;
    std::atomic<uint16_t> bound_port_{0};
    std::atomic<bool> stop_{false};
    std::thread accept_thread_;

    std::mutex workers_mu_;
    std::condition_variable workers_cv_;
    uint32_t active_workers_ = 0;
};

} // namespace pf::srv
