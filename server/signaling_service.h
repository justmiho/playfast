// 信令与设备注册核心（运行在独立 Signaling 线程，绝不阻塞中继 Worker 转发热路径）：
//   - 首包 SignalFrame v3（按账号/设备签发的 pfc_ 凭据）与可选 v2 黑洞鉴权（验签失败 0 字节静默丢弃）；
//   - 无状态 Cookie 挑战 + ECDSA P-256 持久化设备归属注册表（devices.tab）与 AuthStore 同账号绑定联动；
//   - 9 位设备 ID 碰撞自动分配新空闲 ID；
//   - 轻量 HMAC 心跳、在线状态实时通知（唤醒同账号控制端长轮询）、按用户限速与后台强制断线调度。
#pragma once

#include "auth_store.h"
#include "net/wan_protocol.h"
#include "relay_worker.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pf::srv {

struct SignalingStats {
    uint64_t packets_received = 0;
    uint64_t auth_drops_silent = 0;
    uint64_t replay_drops = 0;
    uint64_t rate_limit_drops = 0;
    uint64_t hosts_registered_total = 0;
    uint64_t hosts_online = 0;
    uint64_t id_reassignments = 0;
    uint64_t connect_grants = 0;
    uint64_t connect_offline = 0;
};

struct RelayAllocation {
    uint32_t worker_index = 0;
    uint16_t relay_port = 0;
    uint32_t slot_token24 = 0;
    std::array<uint8_t, 16> client_bind_key{};
    std::array<uint8_t, 16> host_bind_key{};
};

struct OnlineHostSnapshot {
    std::string device_id;
    uint64_t owner_user_id = 0;
    std::string owner_username;
    std::string srflx_endpoint;
    uint64_t connected_epoch_sec = 0;
    uint64_t last_seen_epoch_sec = 0;
};

struct ActiveRelayGrantSnapshot {
    uint64_t offer_id = 0;
    uint64_t controller_user_id = 0;
    std::string controller_username;
    std::string client_endpoint;
    std::string host_device_id;
    uint64_t host_owner_user_id = 0;
    std::string host_owner_username;
    uint32_t worker_index = 0;
    uint32_t slot_token24 = 0;
    uint32_t max_kbps = 0;
    bool force_relay = false;
    uint64_t created_epoch_sec = 0;
};

class SignalingService {
public:
    using SendFn = std::function<void(const pf::net::WireEndpoint &to, const uint8_t *data, size_t len)>;
    using AllocRelayFn = std::function<bool(RelayAllocation &out)>;
    using AllocRelayRatedFn = std::function<bool(uint32_t max_kbps, RelayAllocation &out)>;
    using ReleaseRelayFn = std::function<void(uint32_t worker_index, uint32_t slot_token24)>;

    SignalingService();

    bool init(const pf::net::ServerAuthKeys &auth_keys, const std::string &data_dir, uint32_t public_relay_ipv4_be,
              AllocRelayFn alloc_relay, ReleaseRelayFn release_relay, std::string &error);

    // 挂载账号与权限存储引擎（启用 SignalFrame v3 账号/设备级鉴权、按用户中继带宽限速与上下线实时推送）。
    void attach_auth_store(AuthStore *auth_store, AllocRelayRatedFn rated_alloc_relay, bool allow_legacy_v2 = true);

    // 重置/轮换服务器密钥时调用：更新鉴权密钥并强制清空所有旧的在线 host_token。
    void rotate_server_keys(const pf::net::ServerAuthKeys &new_keys);

    void on_datagram(const pf::net::WireEndpoint &src, const uint8_t *data, size_t len, uint64_t now_ms,
                     const SendFn &send);

    void tick(uint64_t now_ms);

    SignalingStats stats() const;
    std::vector<OnlineHostSnapshot> snapshot_online_hosts() const;
    std::vector<ActiveRelayGrantSnapshot> snapshot_active_grants() const;

    bool is_device_id_registered_to_other_pubkey(
        std::string_view device_id,
        const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const;

    // 管理员禁用账号、解绑设备或强制踢出中继会话时即时回收在线表与中继槽位。
    void revoke_user_or_device(uint64_t user_id, const std::string &device_id_or_empty);
    bool kick_relay_grant(uint64_t offer_id);

private:
    struct RegisteredDevice {
        std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> pubkey_p256{};
        std::array<uint8_t, 32> cert_fingerprint{};
        uint64_t last_seen_epoch_sec = 0;
    };

    struct OnlineHost {
        std::string device_id;
        uint64_t registration = 0;
        uint64_t owner_user_id = 0;
        std::string owner_username;
        uint32_t effective_max_kbps = 0;
        pf::net::ServerAuthKeys signal_keys{};
        pf::net::WireEndpoint srflx{};
        std::vector<pf::net::WireEndpoint> lan_candidates;
        std::array<uint8_t, 32> cert_fingerprint{};
        std::array<uint8_t, 16> host_token{};
        uint64_t connected_epoch_sec = 0;
        uint64_t last_seen_epoch_sec = 0;
        uint64_t last_seen_ms = 0;
        uint64_t latest_host_ts_ms = 0;
    };

    struct PendingOffer {
        uint64_t offer_id = 0;
        std::string host_device_id;
        uint64_t registration = 0;
        pf::net::WireEndpoint client{};
        pf::net::ServerAuthKeys client_signal_keys{};
        uint32_t request_id = 0;
        bool notify_busy = false;
        uint32_t worker_index = 0;
        uint32_t slot_token24 = 0;
        uint64_t created_ms = 0;
    };

    struct ActiveGrantRecord {
        ActiveRelayGrantSnapshot snap{};
        uint64_t created_ms = 0;
    };

    struct ConnectDedupKey {
        uint32_t client_addr_be = 0;
        uint16_t client_port_be = 0;
        std::string host_device_id;
        bool operator==(const ConnectDedupKey &o) const
        {
            return client_addr_be == o.client_addr_be && client_port_be == o.client_port_be
                && host_device_id == o.host_device_id;
        }
    };

    struct ConnectDedupKeyHash {
        size_t operator()(const ConnectDedupKey &k) const noexcept
        {
            const uint64_t ep = (static_cast<uint64_t>(k.client_addr_be) << 16) | k.client_port_be;
            return std::hash<uint64_t>{}(ep) ^ (std::hash<std::string>{}(k.host_device_id) * 0x9E3779B97F4A7C15ull);
        }
    };

    struct CachedConnectGrant {
        uint64_t created_ms = 0;
        uint64_t registration = 0;
        uint32_t request_id = 0;
        uint64_t offer_id = 0;
        std::vector<std::pair<uint32_t, uint64_t>> retired;
        bool busy = false;
        bool notify_busy = false;
        bool force_relay = false;
        pf::net::SignalSessionOffer offer{};
        pf::net::SignalConnectGrant grant{};
    };

    struct IpRateBucket {
        uint64_t window_sec = 0;
        uint32_t count = 0;
    };

    struct NonceKey {
        uint64_t cred_id = 0;
        std::array<uint8_t, pf::net::kSignalNonceSize> bytes{};
        bool operator==(const NonceKey &o) const { return cred_id == o.cred_id && bytes == o.bytes; }
    };

    struct NonceKeyHash {
        size_t operator()(const NonceKey &k) const noexcept
        {
            uint64_t h1 = 0;
            uint32_t h2 = 0;
            std::memcpy(&h1, k.bytes.data(), sizeof(h1));
            std::memcpy(&h2, k.bytes.data() + sizeof(h1), sizeof(h2));
            return static_cast<size_t>(h1 ^ (static_cast<uint64_t>(h2) * 0x9E3779B97F4A7C15ull) ^ k.cred_id);
        }
    };

    bool load_registry_locked(std::string &error);
    bool save_registry_locked();
    bool evict_inactive_devices_locked(uint64_t now_epoch_sec);
    bool ensure_registry_capacity_locked(uint64_t now_epoch_sec);
    std::string allocate_free_device_id_locked(
        const std::function<bool(std::string_view)> &extra_conflict_check);
    bool check_rate_limit_locked(uint32_t ipv4_be, uint64_t now_ms);
    void prune_expired_nonces_locked(uint64_t now_ms);
    bool check_and_record_nonce_locked(uint64_t cred_id,
                                       const std::array<uint8_t, pf::net::kSignalNonceSize> &nonce, uint64_t now_ms);
    static void send_reply_with_keys(const pf::net::WireEndpoint &to, const pf::net::SignalHeader &hdr,
                                     const std::vector<uint8_t> &body, const pf::net::ServerAuthKeys &keys,
                                     const SendFn &send);

    mutable std::mutex mu_;

    pf::net::ServerAuthKeys auth_keys_{};
    AuthStore *auth_store_ = nullptr;
    AllocRelayRatedFn rated_alloc_relay_;
    bool allow_legacy_v2_ = true;

    std::array<uint8_t, 32> cookie_secret_{};
    std::string registry_path_;
    uint32_t public_relay_ipv4_be_ = 0; // 0 = 下发 0.0.0.0，客户端自动沿用信令服务器 IP
    AllocRelayFn alloc_relay_;
    ReleaseRelayFn release_relay_;

    std::unordered_map<std::string, RegisteredDevice> registry_;
    std::unordered_map<std::string, OnlineHost> online_hosts_;
    std::unordered_map<uint64_t, PendingOffer> pending_offers_;
    std::unordered_map<uint64_t, ActiveGrantRecord> active_grants_;
    std::unordered_map<ConnectDedupKey, CachedConnectGrant, ConnectDedupKeyHash> recent_connect_grants_;
    std::unordered_map<uint32_t, IpRateBucket> ip_rate_limits_;

    static constexpr uint64_t kConnectGrantDedupTtlMs = 10000;
    static constexpr uint64_t kActiveGrantTrackTtlMs = 6ull * 3600ull * 1000ull; // 6 小时跟踪上限
    static constexpr size_t kMaxActiveGrantRecords = 4096;
    static constexpr size_t kMaxRegisteredDevices = 100000;
    static constexpr uint64_t kDeviceInactiveEvictSec = 90ull * 24ull * 3600ull; // 90 天未活跃自动淘汰
    static constexpr uint64_t kRegistrySweepIntervalMs = 3600ull * 1000ull;      // 每小时巡检一次

    static constexpr size_t kNonceCacheCapacity = 32768;
    static constexpr uint64_t kNonceTtlMs = 300000;
    std::unordered_set<NonceKey, NonceKeyHash> recent_nonce_set_;
    std::deque<std::pair<NonceKey, uint64_t>> recent_nonce_fifo_;

    uint64_t next_offer_id_ = 1;
    uint64_t next_registration_ = 1;
    uint64_t last_cleanup_ms_ = 0;
    uint64_t last_registry_sweep_ms_ = 0;
    SignalingStats stats_{};
};

} // namespace pf::srv
