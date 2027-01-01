// 单端口 NAT 穿透、4 字节裸 UDP 中继路由与信令驻留状态机（供 StreamHost 与 RemoteSession 复用同一个 UdpSocket）。
//
// 核心机制：
//   - PeerRouteTable：带发布代次的双缓冲路径表，采集/音频/控制/输入线程读取一致的路由快照；
//   - HostSignalingAgent：被控端单端口信令注册（Cookie + ECDSA）、15 秒 HMAC 心跳、ID 碰撞重分配与来电打洞/中继绑定；
//   - ClientWanConnector：控制端按设备 ID 寻址、并发打洞 + 4B 中继预热（200 ms Happy Eyeballs 优先直连，
//     超时无感起中继，后台打通后原子热升级回 P2P 直连且不断流）。
#pragma once

#include "playfast/core.h"

#include "identity.h"
#include "stun_client.h"
#include "udp_socket.h"
#include "wan_protocol.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pf::net {

struct PeerRoute {
    pf_connection_mode mode = PF_CONN_NONE;
    Endpoint wire_target{}; // Direct 时为对端真实 IP:Port；Relay 时为中继服务器 IP:Port
    uint8_t relay_dir_byte = kWireRelayC2H;
    uint32_t relay_slot_token24 = 0;
    Endpoint logical_peer{};

    bool operator==(const PeerRoute &) const = default;
    bool matches(const Endpoint &peer) const
    {
        return mode != PF_CONN_NONE && logical_peer != Endpoint{} && logical_peer == peer;
    }

    // Synchronous sink: Winsock and the in-memory transport share the exact
    // path selection and scatter/gather prefix without a virtual call.
    template<class Sink>
    bool send(Sink &sink, const uint8_t *data, size_t size) const
    {
        if (mode == PF_CONN_DIRECT) return sink.send_to(wire_target, data, size);
        if (mode != PF_CONN_RELAY) return false;
        uint8_t header[kRelayHeaderSize];
        write_relay_header(relay_dir_byte, relay_slot_token24, header);
        return sink.send_to_prefix4(wire_target, header, data, size);
    }
};

// Both WAN receivers validate the source endpoint before calling this.
// Only expose the inner datagram once direction and slot generation match.
inline bool relay_payload(const uint8_t *data, size_t size, uint8_t expected_direction, uint32_t expected_slot,
                          const uint8_t *&inner, size_t &inner_size)
{
    uint8_t direction = 0;
    uint32_t slot = 0;
    if (!read_relay_header(data, size, direction, slot) || direction != expected_direction || slot != expected_slot)
        return false;
    inner = data + kRelayHeaderSize;
    inner_size = size - kRelayHeaderSize;
    return true;
}

// One control-thread writer. Readers never hold a bank across a send.
class PeerRouteTable {
public:
    PeerRouteTable();

    void clear();
    void set_direct(const Endpoint &peer, const Endpoint &logical = {});
    void set_relay(const Endpoint &relay_server, uint8_t dir_byte, uint32_t slot_token24, const Endpoint &logical = {});

    pf_connection_mode mode() const;
    PeerRoute snapshot() const;
    PeerRoute for_host_peer(const Endpoint &peer) const;
    bool send(UdpSocket &socket, const uint8_t *data, size_t size) const;

private:
    void publish(const PeerRoute &route);
    // A slow reader can still be copying the bank on its next reuse. Every
    // field is atomic, not just the publication counter.
    struct Bank {
        std::atomic<Endpoint> target{Endpoint{}}, logical{Endpoint{}};
        std::atomic<pf_connection_mode> mode{PF_CONN_NONE};
        std::atomic<uint8_t> direction{kWireRelayC2H};
        std::atomic<uint32_t> token{0};
    } slots_[2];
    std::atomic<uint64_t> generation_{0};
};

// Local transport aliases, not identities or wire addresses. A connector
// allocates one per accepted offer, never per relay/direct path change.
inline constexpr uint64_t kWanPeerLimit = (uint64_t{1} << 23) * 50000;
Endpoint make_wan_logical_peer(uint64_t ordinal);
class WanPeerSequence {
public:
    Endpoint next()
    {
        if (issued_ == kWanPeerLimit) return {};
        return make_wan_logical_peer(++issued_);
    }
private:
    uint64_t issued_ = 0;
};

// ---- 被控端信令驻留 + 来电打洞/中继协调器 ----

class HostSignalingAgent {
public:
    enum class InboundAction : uint8_t {
        pass_through = 0,  // 非 WAN 控制/中继包（局域网直连包，交由原路径处理）
        consumed = 1,      // 已内部消费（信令响应、RelayBindAck、PunchProbe/Ack）
        deliver_inner = 2, // 已解包 WAN 内层包（0x08 脱 4B 头或已验签直连 P2P 包），交由 QUIC/媒体层处理
    };

    using IdReassignedCb = std::function<void(const std::string &new_device_id)>;

    bool init(std::string_view server_address, std::string_view server_key, uint16_t local_port,
              const HostIdentity &identity, bool allow_reassign, IdReassignedCb on_id_reassigned, std::string &error);

    bool enabled() const { return enabled_; }
    bool online() const { return online_.load(std::memory_order_acquire); }
    const Endpoint &server_endpoint() const { return server_ep_; }
    PeerRouteTable &route() { return route_; }
    const PeerRouteTable &route() const { return route_; }
    uint32_t relay_max_kbps() const { return relay_max_kbps_.load(std::memory_order_acquire); }
    const std::vector<WireEndpoint> &stun_candidates() const { return stun_.candidates(); }

    bool is_active_logical_peer(const Endpoint &ep) const;
    void clear_active_offer();

    // 定期在 StreamHost::control_main 调用，驱动注册重试、15 秒心跳、打洞探测与中继保活。
    void tick(int64_t now_us, bool host_busy, UdpSocket &socket);

    // 拦截并处理发往共享 UDP socket 的包。
    InboundAction on_datagram(const Endpoint &from, const uint8_t *data, size_t size, int64_t now_us, bool host_busy,
                              UdpSocket &socket, Endpoint &out_logical_peer, const uint8_t *&out_inner,
                              size_t &out_inner_size);

private:
    enum class RegState : uint8_t {
        idle = 0,
        hello_sent,
        register_sent,
        online,
    };

    struct ActiveOffer {
        bool active = false;
        uint64_t offer_id = 0;
        Endpoint logical_peer{};
        std::array<uint8_t, 16> session_nonce{};
        Endpoint relay_ep{};
        uint32_t slot_token24 = 0;
        bool force_relay = false;
        std::array<uint8_t, 16> host_bind_key{};
        std::vector<Endpoint> client_candidates;
        std::vector<Endpoint> verified_direct_peers;
        int64_t started_us = 0;
        int64_t next_bind_us = 0;
        int64_t next_punch_us = 0;
        uint16_t bind_seq = 1;
        uint16_t punch_seq = 1;
        bool relay_bound = false;
        bool direct_nominated = false;
    };

    void send_signal(SignalOp op, SignalStatus status, uint32_t req_id, const std::vector<uint8_t> &body,
                     int64_t now_us, UdpSocket &socket);
    void send_hello(int64_t now_us, UdpSocket &socket);
    void send_register(int64_t now_us, UdpSocket &socket);
    void send_heartbeat(int64_t now_us, UdpSocket &socket);
    void send_relay_bind(int64_t now_us, UdpSocket &socket);
    void send_punch_probes(int64_t now_us, UdpSocket &socket);
    bool is_verified_direct_peer(const Endpoint &ep) const;
    std::vector<WireEndpoint> build_reported_candidates() const;

    bool enabled_ = false;
    Endpoint server_ep_{};
    ServerAuthKeys auth_keys_{};
    uint16_t local_port_ = 0;
    HostIdentity identity_{};
    std::array<uint8_t, kP256UncompressedPubKeySize> pubkey_p256_{};
    std::array<uint8_t, 32> cert_fp_bin_{};
    std::vector<WireEndpoint> lan_candidates_;
    StunGatherer stun_{};
    bool allow_reassign_ = true;
    IdReassignedCb on_id_reassigned_;

    RegState reg_state_ = RegState::idle;
    std::atomic<bool> online_{false};
    std::array<uint8_t, 32> challenge_cookie_{};
    std::array<uint8_t, 16> host_token_{};
    uint32_t next_req_id_ = 1;
    uint32_t reg_first_req_id_ = 0;
    uint32_t pending_req_id_ = 0;
    uint32_t last_heartbeat_req_id_ = 0;
    uint64_t last_offer_id_ = 0;
    std::array<uint8_t, 16> last_offer_mac_{}; // verified body of the latest offer in this registration
    bool last_offer_accepted_ = false;
    int64_t next_reg_action_us_ = 0;
    int64_t next_reg_warning_us_ = 0;
    int64_t last_server_ack_us_ = 0;
    uint32_t heartbeat_interval_ms_ = 15000;

    ActiveOffer offer_{};
    WanPeerSequence peers_; // not reset by re-registration or clear_active_offer()
    PeerRouteTable route_{};
    std::atomic<uint32_t> relay_max_kbps_{0};
};

// ---- 控制端信令拨号 + 并发打洞/中继竞速器 ----

class ClientWanConnector {
public:
    enum class State : uint8_t {
        idle = 0,
        gathering_stun,   // 短暂并行探测本机 STUN 公网反射地址（<= 180 ms，收到回包即刻建连）
        requesting_grant, // 正在向信令服务器请求目标设备的候选地址与中继凭证
        probing,          // 并发 P2P 打洞 + 中继槽位预热（200 ms 优先窗口）
        ready,            // 路径已就绪（Direct 或 Relay），可立即跑 QUIC + 媒体（若在 Relay 仍可后台热升级回 P2P）
        failed,
    };

    enum class InboundAction : uint8_t {
        ignored = 0,
        consumed = 1,      // 已内部消费（信令响应、RelayBindAck、PunchProbe/Ack）
        deliver_inner = 2, // 已解包有效对端内层包（0x09 脱 4B 头或直连包），供 QUIC/媒体层消费
    };

    bool init(std::string_view server_address, std::string_view server_key, std::string_view target_device_id,
              uint16_t local_port, bool force_relay, std::string &error);

    void start_attempt(int64_t now_us, UdpSocket &socket);
    void retire_attempt();
    bool retry_due() const { return state_ == State::idle || (failed() && !permanent_rejection_); }
    void mark_authenticated() { if (ready()) authenticated_ = true; }
    void tick(int64_t now_us, UdpSocket &socket);

    InboundAction on_datagram(const Endpoint &from, const uint8_t *data, size_t size, int64_t now_us, UdpSocket &socket,
                              const uint8_t *&out_inner, size_t &out_inner_size);

    State state() const { return state_; }
    bool ready() const { return state_ == State::ready; }
    bool failed() const { return state_ == State::failed; }
    bool permanent_rejection() const { return permanent_rejection_; }
    bool relay_bound() const { return relay_bound_; }
    bool has_direct_candidate() const { return have_best_direct_; }
    pf_result error_result() const { return error_result_; }
    const std::string &error_message() const { return error_message_; }

    const Endpoint &logical_peer() const { return logical_peer_; }
    const std::string &resolved_host_cert_fingerprint() const { return host_cert_fp_hex_; }
    uint32_t relay_max_kbps() const { return relay_max_kbps_.load(std::memory_order_acquire); }
    PeerRouteTable &route() { return route_; }
    const PeerRouteTable &route() const { return route_; }
    bool upgraded_to_direct() const { return upgraded_from_relay_; }
    const std::vector<WireEndpoint> &stun_candidates() const { return stun_.candidates(); }

private:
    void begin_grant_request(int64_t now_us, UdpSocket &socket);
    void send_connect_req(int64_t now_us, UdpSocket &socket);
    void send_relay_bind(int64_t now_us, UdpSocket &socket);
    void send_punch_probes(int64_t now_us, bool nominate, UdpSocket &socket);
    void select_direct(const Endpoint &ep, int64_t now_us, UdpSocket &socket);
    void select_relay(int64_t now_us);
    bool is_known_host_candidate(const Endpoint &ep) const;
    std::vector<WireEndpoint> build_reported_candidates() const;

    Endpoint server_ep_{};
    ServerAuthKeys auth_keys_{};
    std::string target_device_id_;
    uint16_t local_port_ = 0;
    bool force_relay_ = false;
    int64_t punch_delay_us_ = 0; // 可由 PF_WAN_DELAY_PUNCH_MS 注入，用于自动化测试验证 Relay->P2P 热升级
    std::vector<WireEndpoint> lan_candidates_;
    StunGatherer stun_{};
    int64_t stun_start_us_ = 0;

    State state_ = State::idle;
    bool authenticated_ = false;
    bool host_confirmed_offer_ = false;
    bool permanent_rejection_ = false;
    pf_result error_result_ = PF_OK;
    std::string error_message_;

    uint32_t next_req_id_ = 1;
    uint32_t pending_req_id_ = 0;
    int64_t attempt_start_us_ = 0;
    int64_t next_req_us_ = 0;

    // CONNECT_GRANT 下发的配对信息
    uint64_t offer_id_ = 0;
    Endpoint logical_peer_{};
    WanPeerSequence peers_;
    std::string host_cert_fp_hex_;
    std::array<uint8_t, 16> session_nonce_{};
    Endpoint relay_ep_{};
    uint32_t slot_token24_ = 0;
    std::array<uint8_t, 16> client_bind_key_{};
    std::vector<Endpoint> host_candidates_;

    int64_t grant_received_us_ = 0;
    uint32_t post_grant_req_retries_ = 0;
    int64_t next_bind_us_ = 0;
    int64_t next_punch_us_ = 0;
    uint16_t bind_seq_ = 1;
    uint16_t punch_seq_ = 1;
    bool relay_bound_ = false;
    bool have_best_direct_ = false;
    Endpoint best_direct_ep_{};
    int64_t best_direct_rtt_us_ = INT64_MAX;
    bool upgraded_from_relay_ = false;

    PeerRouteTable route_{};
    std::atomic<uint32_t> relay_max_kbps_{0};
};

} // namespace pf::net
