#include "nat_traversal.h"

#include "../log.h"

#include <algorithm>
#include <cstdlib>

namespace pf::net {

#if defined(PF_ROUTE_PROBE)
void route_read_pause(); // isolated test copy only; never called by the product
#endif

namespace {

constexpr int64_t kClientStunGatherTimeoutUs = 180000; // 客户端拨号前最多等 180 ms 收集 STUN 公网反射地址
constexpr int64_t kP2pHeadStartUs = 200000;      // P2P 优先窗口 200 ms（未通立即转中继出画面）
constexpr int64_t kRelayFallbackForceUs = 600000; // 最迟 600 ms 切入中继兜底
constexpr int64_t kLiveUpgradeWindowUs = 2500000; // 会话起播后前 2.5 秒继续后台尝试 P2P 热升级
constexpr int64_t kConnectGrantTimeoutUs = 5000000;
constexpr int64_t kConnectReqRetryUs = 900000;    // 信令建连重传间隔 900 ms，避免高 RTT/代理链路误触发重复建连
constexpr int64_t kPostGrantConnectReqMaxWindowUs = 7500000; // 自发起连接起最多 7.5 秒内补发（严格小于服务端 10s Dedup TTL）
constexpr uint32_t kPostGrantConnectReqMaxRetries = 4;       // probing/ready 且未认证阶段最多补发 4 次
constexpr int64_t kRelayBindRetryUs = 50000;
constexpr int64_t kRelayKeepaliveUs = 15000000;
constexpr int64_t kPunchIntervalUs = 40000;
constexpr int64_t kLatePunchIntervalUs = 100000;
constexpr int64_t kRegistrationTimeoutUs = 5000000;
constexpr int64_t kRegistrationWarningIntervalUs = 30000000;

int64_t read_env_delay_punch_us()
{
    std::string val;
#if defined(_WIN32)
    char *buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, "PF_WAN_DELAY_PUNCH_MS") == 0 && buf != nullptr) {
        val.assign(buf);
        std::free(buf);
    }
#else
    if (const char *env = std::getenv("PF_WAN_DELAY_PUNCH_MS"); env != nullptr) {
        val.assign(env);
    }
#endif
    if (val.empty()) {
        return 0;
    }
    const long ms = std::strtol(val.c_str(), nullptr, 10);
    if (ms <= 0 || ms > 5000) {
        return 0;
    }
    return static_cast<int64_t>(ms) * 1000ll;
}

bool endpoint_in_list(const std::vector<Endpoint> &list, const Endpoint &ep)
{
    for (const Endpoint &e : list) {
        if (e == ep) {
            return true;
        }
    }
    return false;
}

void push_unique_endpoint(std::vector<Endpoint> &list, const Endpoint &ep)
{
    if (ep.addr == 0 || ep.port == 0 || endpoint_in_list(list, ep)) {
        return;
    }
    list.push_back(ep);
}

uint32_t random_initial_req_id()
{
    uint32_t v = 0;
    if (!random_bytes_csprng(reinterpret_cast<uint8_t *>(&v), sizeof(v)) || v == 0) {
        v = 1;
    }
    return v;
}

bool req_id_in_window(uint32_t id, uint32_t first, uint32_t last)
{
    return static_cast<uint32_t>(id - first) <= static_cast<uint32_t>(last - first);
}

// 组装上报给信令服务器的候选地址：STUN 公网反射地址最优先（排在最前面避免被过多虚拟网卡挤掉），
// 随后附带本机物理局域网候选，最多占 kMaxWanCandidates - 1 席以为服务端 recvfrom 观测地址留出备选位。
std::vector<WireEndpoint> merge_reported_candidates(const std::vector<WireEndpoint> &stun_candidates,
                                                    const std::vector<WireEndpoint> &lan_candidates)
{
    std::vector<WireEndpoint> out;
    constexpr size_t kReportCap = kMaxWanCandidates > 1 ? (kMaxWanCandidates - 1) : kMaxWanCandidates;
    out.reserve(kReportCap);
    auto add_unique = [&](const WireEndpoint &ep) {
        if (!ep.valid() || out.size() >= kReportCap) {
            return;
        }
        for (const WireEndpoint &existing : out) {
            if (existing == ep) {
                return;
            }
        }
        out.push_back(ep);
    };
    for (const WireEndpoint &ep : stun_candidates) {
        add_unique(ep);
    }
    for (const WireEndpoint &ep : lan_candidates) {
        add_unique(ep);
    }
    return out;
}

std::string format_endpoint_list(const std::vector<Endpoint> &eps)
{
    std::string out = "[";
    for (size_t i = 0; i < eps.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += to_string(eps[i]);
    }
    out += "]";
    return out;
}

std::string format_wire_endpoint_list(const std::vector<WireEndpoint> &eps)
{
    std::string out = "[";
    for (size_t i = 0; i < eps.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += format_wire_endpoint(eps[i]);
    }
    out += "]";
    return out;
}

} // namespace

// ---- PeerRouteTable ----

PeerRouteTable::PeerRouteTable() = default;

void PeerRouteTable::publish(const PeerRoute &route)
{
    // Single writer. Repeated packets on an unchanged relay need no stores.
    if (route == snapshot()) return;
    const auto next = generation_.load(std::memory_order_relaxed) + 1;
    auto &bank = slots_[next & 1u];
    bank.target.store(route.wire_target, std::memory_order_release);
    bank.logical.store(route.logical_peer, std::memory_order_release);
    bank.mode.store(route.mode, std::memory_order_release);
    bank.direction.store(route.relay_dir_byte, std::memory_order_release);
    bank.token.store(route.relay_slot_token24, std::memory_order_release);
    generation_.store(next, std::memory_order_release);
}

void PeerRouteTable::clear()
{
    publish({});
}

void PeerRouteTable::set_direct(const Endpoint &peer, const Endpoint &logical)
{
    PeerRoute r{};
    r.mode = PF_CONN_DIRECT;
    r.wire_target = peer;
    r.logical_peer = logical;
    publish(r);
}

void PeerRouteTable::set_relay(const Endpoint &relay_server, uint8_t dir_byte, uint32_t slot_token24, const Endpoint &logical)
{
    PeerRoute r{};
    r.mode = PF_CONN_RELAY;
    r.wire_target = relay_server;
    r.relay_dir_byte = dir_byte;
    r.relay_slot_token24 = slot_token24;
    r.logical_peer = logical;
    publish(r);
}

pf_connection_mode PeerRouteTable::mode() const
{
    return snapshot().mode;
}

PeerRoute PeerRouteTable::snapshot() const
{
    for (;;) {
        const auto before = generation_.load(std::memory_order_acquire);
        const auto &bank = slots_[before & 1u];
        PeerRoute r;
        r.wire_target = bank.target.load(std::memory_order_acquire);
#if defined(PF_ROUTE_PROBE)
        route_read_pause();
#endif
        r.logical_peer = bank.logical.load(std::memory_order_acquire);
        r.mode = bank.mode.load(std::memory_order_acquire);
        r.relay_dir_byte = bank.direction.load(std::memory_order_acquire);
        r.relay_slot_token24 = bank.token.load(std::memory_order_acquire);
        // Seeing any field from a reused bank also acquires the intervening
        // publication, so the final read cannot still see 'before'.
        if (before == generation_.load(std::memory_order_acquire)) return r;
    }
}

PeerRoute PeerRouteTable::for_host_peer(const Endpoint &peer) const
{
    const auto r = snapshot();
    if (r.matches(peer)) return r;
    // Never treat an obsolete synthetic WAN destination as a LAN address.
    const auto w = endpoint_to_wire(peer);
    if ((w.addr_be & 0xff000001u) == 0xf0000001u && w.port_be >= 10000 && w.port_be < 60000) return {};
    return {PF_CONN_DIRECT, peer};
}

bool PeerRouteTable::send(UdpSocket &socket, const uint8_t *data, size_t size) const
{
    return snapshot().send(socket, data, size);
}

Endpoint make_wan_logical_peer(uint64_t ordinal)
{
    // Reserve bit zero instead of discarding it from the input. Reject
    // exhaustion rather than wrapping or truncating an external offer ID.
    if (!ordinal || ordinal > kWanPeerLimit) return {};
    const auto index = ordinal - 1;
    WireEndpoint w{};
    w.addr_be = 0xF0000001u | (static_cast<uint32_t>(index & 0x007fffffu) << 1);
    w.port_be = static_cast<uint16_t>(10000u + (index >> 23));
    return wire_to_endpoint(w);
}

// ---- HostSignalingAgent ----

bool HostSignalingAgent::init(std::string_view server_address, std::string_view server_key, uint16_t local_port,
                              const HostIdentity &identity, bool allow_reassign, IdReassignedCb on_id_reassigned,
                              std::string &error)
{
    enabled_ = false;
    online_.store(false, std::memory_order_release);
    if (server_address.empty()) {
        return true;
    }

    std::string host;
    uint16_t port = 0;
    std::string key;
    if (!parse_server_locator(server_address, server_key, kDefaultServerPort, host, port, key, error)) {
        return false;
    }
    if (!derive_server_auth_keys(key, auth_keys_)) {
        error = "failed to derive signaling auth keys";
        return false;
    }
    if (!resolve(host, port, server_ep_, error)) {
        return false;
    }
    if (!extract_p256_pubkey_and_fingerprint(identity.cert_pem, pubkey_p256_, cert_fp_bin_, error)) {
        return false;
    }

    local_port_ = local_port;
    identity_ = identity;
    allow_reassign_ = allow_reassign;
    on_id_reassigned_ = std::move(on_id_reassigned);
    lan_candidates_ = enumerate_local_ipv4_candidates(local_port_);
    stun_.init(StunGatherer::Mode::host, server_ep_.is_loopback());
    next_reg_warning_us_ = 0;
    reg_state_ = RegState::idle;
    next_req_id_ = random_initial_req_id();
    reg_first_req_id_ = 0;
    pending_req_id_ = 0;
    last_heartbeat_req_id_ = 0;
    last_offer_id_ = 0;
    last_offer_mac_ = {};
    last_offer_accepted_ = false;
    next_reg_action_us_ = 0;
    last_server_ack_us_ = 0;
    offer_ = {};
    route_.clear();
    enabled_ = true;

    log(PF_LOG_INFO, "host: signaling enabled -> %s (key=%s, device_id=%s, lan_candidates=%zu, stun=%s)",
        to_string(server_ep_).c_str(), mask_server_key(key).c_str(), identity_.device_id.c_str(),
        lan_candidates_.size(), stun_.enabled() ? "on" : "off");
    return true;
}

std::vector<WireEndpoint> HostSignalingAgent::build_reported_candidates() const
{
    return merge_reported_candidates(stun_.candidates(), lan_candidates_);
}

bool HostSignalingAgent::is_active_logical_peer(const Endpoint &ep) const
{
    return route_.snapshot().matches(ep);
}

void HostSignalingAgent::clear_active_offer()
{
    offer_ = {};
    route_.clear();
    relay_max_kbps_.store(0, std::memory_order_release);
}

void HostSignalingAgent::send_signal(SignalOp op, SignalStatus status, uint32_t req_id,
                                     const std::vector<uint8_t> &body, int64_t now_us, UdpSocket &socket)
{
    SignalHeader hdr{};
    hdr.version = kSignalProtocolVersion;
    hdr.op = op;
    hdr.status = status;
    hdr.request_id = req_id;
    hdr.timestamp_ms = static_cast<uint64_t>(std::max<int64_t>(now_us / 1000, 1));
    const std::vector<uint8_t> wire = seal_signal_frame(hdr, body.data(), body.size(), auth_keys_.client_to_server);
    if (!wire.empty()) {
        socket.send_to(server_ep_, wire.data(), wire.size());
    }
}

void HostSignalingAgent::send_hello(int64_t now_us, UdpSocket &socket)
{
    SignalHostHello msg{};
    msg.device_id = identity_.device_id;
    msg.cert_fingerprint = cert_fp_bin_;
    msg.pubkey_p256 = pubkey_p256_;
    msg.lan_candidates = build_reported_candidates();
    if (reg_state_ != RegState::hello_sent) {
        reg_first_req_id_ = next_req_id_;
    }
    pending_req_id_ = next_req_id_++;
    send_signal(SignalOp::host_hello, SignalStatus::ok, pending_req_id_, encode_host_hello(msg), now_us, socket);
    reg_state_ = RegState::hello_sent;
    next_reg_action_us_ = now_us + 500000;
}

void HostSignalingAgent::send_register(int64_t now_us, UdpSocket &socket)
{
    const uint64_t ts_ms = static_cast<uint64_t>(std::max<int64_t>(now_us / 1000, 1));
    SignalHostRegister msg{};
    msg.device_id = identity_.device_id;
    msg.cert_fingerprint = cert_fp_bin_;
    msg.pubkey_p256 = pubkey_p256_;
    msg.lan_candidates = build_reported_candidates();
    msg.cookie = challenge_cookie_;
    msg.allow_reassign = allow_reassign_;
    std::string err;
    if (!sign_host_registration(identity_.key_pem, msg.device_id, msg.cert_fingerprint, msg.cookie, ts_ms,
                                msg.ecdsa_signature, err)) {
        log(PF_LOG_ERROR, "host: failed to sign signaling registration: %s", err.c_str());
        next_reg_warning_us_ = 0;
        reg_state_ = RegState::idle;
        next_reg_action_us_ = now_us + 2000000;
        return;
    }

    pending_req_id_ = next_req_id_++;
    SignalHeader hdr{};
    hdr.version = kSignalProtocolVersion;
    hdr.op = SignalOp::host_register;
    hdr.status = SignalStatus::ok;
    hdr.request_id = pending_req_id_;
    hdr.timestamp_ms = ts_ms;
    const std::vector<uint8_t> body = encode_host_register(msg);
    const std::vector<uint8_t> wire = seal_signal_frame(hdr, body.data(), body.size(), auth_keys_.client_to_server);
    if (!wire.empty()) {
        socket.send_to(server_ep_, wire.data(), wire.size());
    }
    reg_state_ = RegState::register_sent;
    next_reg_action_us_ = now_us + 500000;
}

void HostSignalingAgent::send_heartbeat(int64_t now_us, UdpSocket &socket)
{
    SignalHostHeartbeat hb{};
    hb.device_id = identity_.device_id;
    hb.lan_candidates = build_reported_candidates();
    last_heartbeat_req_id_ = next_req_id_++;
    send_signal(SignalOp::host_heartbeat, SignalStatus::ok, last_heartbeat_req_id_, encode_host_heartbeat(hb, host_token_),
                now_us, socket);
    next_reg_action_us_ = now_us + static_cast<int64_t>(heartbeat_interval_ms_) * 1000ll;
}

void HostSignalingAgent::send_relay_bind(int64_t now_us, UdpSocket &socket)
{
    if (!offer_.active) {
        return;
    }
    RelayBindMsg msg{};
    msg.role = RelayRole::host;
    msg.bind_seq = offer_.bind_seq++;
    msg.slot_token24 = offer_.slot_token24;
    msg.timestamp_ms = static_cast<uint32_t>((now_us / 1000) & 0xFFFFFFFFull);
    uint8_t out[kRelayBindSize];
    write_relay_bind(msg, offer_.host_bind_key, out);
    socket.send_to(offer_.relay_ep, out, sizeof(out));
    offer_.next_bind_us = now_us + (offer_.relay_bound ? kRelayKeepaliveUs : kRelayBindRetryUs);
}

void HostSignalingAgent::send_punch_probes(int64_t now_us, UdpSocket &socket)
{
    if (!offer_.active || offer_.force_relay || offer_.direct_nominated) {
        return;
    }
    PunchPacket pkt{};
    pkt.is_ack = false;
    pkt.flags = 0;
    pkt.sequence = offer_.punch_seq++;
    pkt.sent_time_us = now_us;
    uint8_t out[kPunchPacketSize];
    write_punch_packet(pkt, offer_.session_nonce, out);
    for (const Endpoint &cand : offer_.client_candidates) {
        socket.send_to(cand, out, sizeof(out));
    }
    offer_.next_punch_us = now_us + kPunchIntervalUs;
}

bool HostSignalingAgent::is_verified_direct_peer(const Endpoint &ep) const
{
    return endpoint_in_list(offer_.verified_direct_peers, ep) || endpoint_in_list(offer_.client_candidates, ep);
}

void HostSignalingAgent::tick(int64_t now_us, bool host_busy, UdpSocket &socket)
{
    (void)host_busy;
    if (!enabled_) {
        return;
    }
    stun_.tick(now_us, socket);
    if (reg_state_ == RegState::online) {
        if (last_server_ack_us_ > 0 && now_us - last_server_ack_us_ > 45000000) {
            log(PF_LOG_WARNING, "host: signaling server heartbeat timed out; re-registering");
            online_.store(false, std::memory_order_release);
            reg_state_ = RegState::idle;
            next_reg_action_us_ = now_us;
        } else if (now_us >= next_reg_action_us_) {
            send_heartbeat(now_us, socket);
        }
    } else if (now_us >= next_reg_action_us_) {
        if (!next_reg_warning_us_) {
            next_reg_warning_us_ = now_us + kRegistrationTimeoutUs;
        } else if (now_us >= next_reg_warning_us_) {
            log(PF_LOG_WARNING,
                "host: signaling registration timed out (%s); check server address, server key and network; retrying",
                to_string(server_ep_).c_str());
            next_reg_warning_us_ = now_us + kRegistrationWarningIntervalUs;
        }
        send_hello(now_us, socket);
    }

    if (offer_.active) {
        if (now_us >= offer_.next_bind_us && (!offer_.direct_nominated || route_.mode() == PF_CONN_RELAY)) {
            send_relay_bind(now_us, socket);
        }
        if (!offer_.force_relay && !offer_.direct_nominated && (now_us - offer_.started_us <= kLiveUpgradeWindowUs)
            && now_us >= offer_.next_punch_us) {
            send_punch_probes(now_us, socket);
        }
    }
}

HostSignalingAgent::InboundAction HostSignalingAgent::on_datagram(const Endpoint &from, const uint8_t *data,
                                                                  size_t size, int64_t now_us, bool host_busy,
                                                                  UdpSocket &socket, Endpoint &out_logical_peer,
                                                                  const uint8_t *&out_inner, size_t &out_inner_size)
{
    if (!enabled_ || data == nullptr || size == 0) {
        return InboundAction::pass_through;
    }

    // 0. STUN 反射地址响应（0x00..0x03，单端口复用）；发现新公网候选时若已在线立刻补发心跳同步到服务端。
    bool stun_changed = false;
    if (stun_.on_datagram(from, data, size, now_us, stun_changed)) {
        if (stun_changed && reg_state_ == RegState::online) {
            send_heartbeat(now_us, socket);
        }
        return InboundAction::consumed;
    }

    const uint8_t first = data[0];

    // 1. 来自信令服务器的 0x0E 报文
    if (first == kWireSignalFrame && from == server_ep_) {
        SignalHeader hdr{};
        std::vector<uint8_t> payload;
        if (!open_signal_frame(data, size, auth_keys_.server_to_client, hdr, payload)) {
            return InboundAction::consumed;
        }
        switch (hdr.op) {
        case SignalOp::server_challenge: {
            if (reg_state_ != RegState::hello_sent
                || !req_id_in_window(hdr.request_id, reg_first_req_id_, pending_req_id_)) {
                break;
            }
            SignalServerChallenge ch{};
            if (decode_server_challenge(payload.data(), payload.size(), ch)) {
                last_server_ack_us_ = now_us;
                challenge_cookie_ = ch.cookie;
                send_register(now_us, socket);
            }
            break;
        }
        case SignalOp::host_register_ack: {
            if (reg_state_ != RegState::register_sent || hdr.request_id != pending_req_id_) {
                break;
            }
            last_server_ack_us_ = now_us;
            if (hdr.status == SignalStatus::ok || hdr.status == SignalStatus::id_reassigned) {
                SignalHostRegisterAck ack{};
                if (decode_host_register_ack(payload.data(), payload.size(), ack)) {
                    host_token_ = ack.host_token;
                    last_offer_id_ = 0;
                    last_offer_mac_ = {};
                    last_offer_accepted_ = false;
                    last_heartbeat_req_id_ = 0;
                    heartbeat_interval_ms_ = std::clamp<uint32_t>(ack.heartbeat_interval_ms, 5000u, 30000u);
                    if (hdr.status == SignalStatus::id_reassigned && ack.assigned_device_id != identity_.device_id) {
                        log(PF_LOG_WARNING, "host: device ID %s collided on server; reassigned to %s",
                            identity_.device_id.c_str(), ack.assigned_device_id.c_str());
                        identity_.device_id = ack.assigned_device_id;
                        if (on_id_reassigned_) {
                            on_id_reassigned_(ack.assigned_device_id);
                        }
                    }
                    const bool newly_online = !online_.exchange(true, std::memory_order_release);
                    reg_state_ = RegState::online;
                    next_reg_warning_us_ = 0;
                    next_reg_action_us_ = now_us + static_cast<int64_t>(heartbeat_interval_ms_) * 1000ll;
                    if (newly_online) {
                        log(PF_LOG_INFO, "host: signaling online (device_id=%s, server_observed=%s, stun=%s)",
                            identity_.device_id.c_str(), format_wire_endpoint(ack.observed_srflx).c_str(),
                            format_wire_endpoint_list(stun_.candidates()).c_str());
                    }
                }
            } else {
                log(PF_LOG_WARNING, "host: signaling registration rejected (%s); retrying",
                    signal_status_string(hdr.status));
                next_reg_warning_us_ = 0;
                online_.store(false, std::memory_order_release);
                reg_state_ = RegState::idle;
                next_reg_action_us_ = now_us + 2000000;
            }
            break;
        }
        case SignalOp::host_heartbeat_ack: {
            if (reg_state_ != RegState::online || last_heartbeat_req_id_ == 0
                || hdr.request_id != last_heartbeat_req_id_) {
                break;
            }
            SignalHostHeartbeatAck ack{};
            if (decode_host_heartbeat_ack(payload.data(), payload.size(), ack)) {
                last_server_ack_us_ = now_us;
                last_heartbeat_req_id_ = 0;
                if (ack.need_reregister) {
                    online_.store(false, std::memory_order_release);
                    reg_state_ = RegState::idle;
                    next_reg_action_us_ = now_us;
                }
            }
            break;
        }
        case SignalOp::session_offer: {
            if (reg_state_ != RegState::online) {
                break;
            }
            SignalSessionOffer offer{};
            if (!decode_and_verify_session_offer(payload.data(), payload.size(), host_token_, offer)) {
                break;
            }
            if (offer.offer_id == 0 || offer.offer_id < last_offer_id_) {
                break;
            }
            SignalSessionOfferAck ack{};
            ack.offer_id = offer.offer_id;
            ack.device_id = identity_.device_id;
            if (offer.offer_id == last_offer_id_) {
                // Lost ACK: echo the current request ID but never infer a new
                // decision from a later busy flag or repeat relay/punch work.
                if (offer.host_mac != last_offer_mac_ || (last_offer_accepted_ && !offer_.active)) break;
                ack.accepted = last_offer_accepted_;
                send_signal(SignalOp::session_offer_ack, SignalStatus::ok, hdr.request_id,
                            encode_session_offer_ack(ack, host_token_), now_us, socket);
                break;
            }
            last_offer_id_ = offer.offer_id;
            last_offer_mac_ = offer.host_mac;
            last_server_ack_us_ = now_us;
            // Signaling may restart its counter. Only the very same active
            // grant can keep its local peer after re-registration.
            auto relay = wire_to_endpoint(offer.relay_endpoint);
            if (!offer.relay_endpoint.addr_be) relay.addr = server_ep_.addr;
            const bool refresh = offer_.active && offer_.offer_id == offer.offer_id
                && offer_.session_nonce == offer.session_nonce && offer_.slot_token24 == offer.slot_token24
                && offer_.relay_ep == relay && offer_.host_bind_key == offer.host_bind_key
                && offer_.force_relay == offer.force_relay;
            const auto logical = refresh ? offer_.logical_peer : host_busy ? Endpoint{} : peers_.next();
            ack.accepted = logical != Endpoint{};
            last_offer_accepted_ = ack.accepted;
            send_signal(SignalOp::session_offer_ack, SignalStatus::ok, hdr.request_id,
                        encode_session_offer_ack(ack, host_token_), now_us, socket);
            if (!ack.accepted) {
                break;
            }
            if (refresh) {
                // Existing path and timers survive re-registration.
                break;
            }

            offer_ = {};
            offer_.active = true;
            offer_.offer_id = offer.offer_id;
            offer_.logical_peer = logical;
            offer_.session_nonce = offer.session_nonce;
            offer_.relay_ep = relay;
            offer_.slot_token24 = offer.slot_token24;
            offer_.force_relay = offer.force_relay;
            offer_.host_bind_key = offer.host_bind_key;
            for (const WireEndpoint &w : offer.client_candidates) {
                push_unique_endpoint(offer_.client_candidates, wire_to_endpoint(w));
            }
            offer_.started_us = now_us;
            relay_max_kbps_.store(0, std::memory_order_release);

            // 初始路由先指向 Relay（随时接受直连 P2P 提名升级），并发发起 RelayBind + PunchProbe！
            route_.set_relay(offer_.relay_ep, kWireRelayH2C, offer_.slot_token24, offer_.logical_peer);
            send_relay_bind(now_us, socket);
            if (!offer_.force_relay) {
                send_punch_probes(now_us, socket);
            }
            log(PF_LOG_INFO, "host: accepted signaling offer #%llu (relay=%s slot=%u client_candidates=%s force_relay=%u)",
                static_cast<unsigned long long>(offer_.offer_id), to_string(offer_.relay_ep).c_str(),
                offer_.slot_token24, format_endpoint_list(offer_.client_candidates).c_str(),
                offer_.force_relay ? 1u : 0u);
            break;
        }
        default:
            break;
        }
        return InboundAction::consumed;
    }

    // 2. RelayBindAck (0x0B)
    if (first == kWireRelayBindAck && offer_.active && from == offer_.relay_ep) {
        RelayBindAckMsg ack{};
        if (parse_relay_bind_ack(data, size, ack) && ack.slot_token24 == offer_.slot_token24
            && ack.status == RelayBindStatus::ok) {
            offer_.relay_bound = true;
            offer_.next_bind_us = now_us + kRelayKeepaliveUs;
            relay_max_kbps_.store(ack.max_relay_kbps, std::memory_order_release);
        }
        return InboundAction::consumed;
    }

    // 3. P2P 打洞包（0x0C PunchProbe / 0x0D PunchAck）
    if ((first == kWirePunchProbe || first == kWirePunchAck) && offer_.active) {
        PunchPacket pkt{};
        if (!parse_and_verify_punch_packet(data, size, offer_.session_nonce, pkt)) {
            return InboundAction::consumed;
        }
        push_unique_endpoint(offer_.verified_direct_peers, from);
        if (!pkt.is_ack) {
            PunchPacket ack{};
            ack.is_ack = true;
            ack.flags = pkt.flags;
            ack.sequence = pkt.sequence;
            ack.sent_time_us = pkt.sent_time_us;
            uint8_t out[kPunchPacketSize];
            write_punch_packet(ack, offer_.session_nonce, out);
            socket.send_to(from, out, sizeof(out));
            if ((pkt.flags & kPunchFlagNominate) != 0) {
                const bool was_relay = (route_.mode() == PF_CONN_RELAY);
                route_.set_direct(from, offer_.logical_peer);
                offer_.direct_nominated = true;
                log(PF_LOG_INFO, "host: %s direct P2P peer %s (offer #%llu)",
                    was_relay ? "upgraded live from relay to" : "selected", to_string(from).c_str(),
                    static_cast<unsigned long long>(offer_.offer_id));
            }
        }
        return InboundAction::consumed;
    }

    // 4. 4 字节裸 UDP 中继数据帧（0x08 C2H）：剥离 4 字节头零拷贝交付给内层 QUIC / 媒体引擎！
    if (first == kWireRelayC2H && offer_.active && from == offer_.relay_ep) {
        if (relay_payload(data, size, kWireRelayC2H, offer_.slot_token24, out_inner, out_inner_size)) {
            if (!offer_.direct_nominated) {
                route_.set_relay(offer_.relay_ep, kWireRelayH2C, offer_.slot_token24, offer_.logical_peer);
            }
            out_logical_peer = offer_.logical_peer;
            return InboundAction::deliver_inner;
        }
        return InboundAction::consumed;
    }

    // 5. 直连 P2P 打洞成功后的内层 QUIC / 媒体包：归一化为同一 logical_peer 以支持无感热切换！
    if (offer_.active && !is_wan_packet_byte(first) && is_verified_direct_peer(from)) {
        if (!offer_.direct_nominated) {
            route_.set_direct(from, offer_.logical_peer);
            offer_.direct_nominated = true;
            log(PF_LOG_INFO, "host: switched active route to direct P2P peer %s", to_string(from).c_str());
        }
        out_logical_peer = offer_.logical_peer;
        out_inner = data;
        out_inner_size = size;
        return InboundAction::deliver_inner;
    }

    return InboundAction::pass_through;
}

// ---- ClientWanConnector ----

bool ClientWanConnector::init(std::string_view server_address, std::string_view server_key,
                              std::string_view target_device_id, uint16_t local_port, bool force_relay,
                              std::string &error)
{
    if (!is_valid_device_id(target_device_id)) {
        error = "invalid target device ID (must be 9..32 digits)";
        return false;
    }
    std::string host;
    uint16_t port = 0;
    std::string key;
    if (!parse_server_locator(server_address, server_key, kDefaultServerPort, host, port, key, error)) {
        return false;
    }
    if (!derive_server_auth_keys(key, auth_keys_)) {
        error = "failed to derive signaling auth keys";
        return false;
    }
    if (!resolve(host, port, server_ep_, error)) {
        return false;
    }

    target_device_id_.assign(target_device_id.data(), target_device_id.size());
    local_port_ = local_port;
    force_relay_ = force_relay;
    punch_delay_us_ = read_env_delay_punch_us();
    lan_candidates_ = enumerate_local_ipv4_candidates(local_port_);
    stun_.init(StunGatherer::Mode::client, server_ep_.is_loopback());
    stun_start_us_ = 0;
    next_req_id_ = random_initial_req_id();
    retire_attempt();

    log(PF_LOG_INFO, "session: dialing device %s via server %s (key=%s, force_relay=%u, stun=%s)",
        target_device_id_.c_str(), to_string(server_ep_).c_str(), mask_server_key(key).c_str(),
        force_relay_ ? 1u : 0u, stun_.enabled() ? "on" : "off");
    return true;
}

std::vector<WireEndpoint> ClientWanConnector::build_reported_candidates() const
{
    return merge_reported_candidates(stun_.candidates(), lan_candidates_);
}

void ClientWanConnector::begin_grant_request(int64_t now_us, UdpSocket &socket)
{
    state_ = State::requesting_grant;
    attempt_start_us_ = now_us;
    pending_req_id_ = next_req_id_++;
    // 上报 STUN 公网候选 + 本机物理 LAN 候选；服务端会把 recvfrom 看到的源地址追加为备选。
    send_connect_req(now_us, socket);
}

void ClientWanConnector::retire_attempt()
{
    state_ = State::idle;
    pending_req_id_ = 0;
    authenticated_ = false;
    host_confirmed_offer_ = false;
    offer_id_ = 0;
    logical_peer_ = {};
    host_cert_fp_hex_.clear();
    session_nonce_.fill(0);
    relay_ep_ = {};
    slot_token24_ = 0;
    client_bind_key_.fill(0);
    permanent_rejection_ = false;
    error_result_ = PF_OK;
    error_message_.clear();
    grant_received_us_ = 0;
    post_grant_req_retries_ = 0;
    relay_bound_ = false;
    have_best_direct_ = false;
    best_direct_ep_ = {};
    best_direct_rtt_us_ = INT64_MAX;
    upgraded_from_relay_ = false;
    host_candidates_.clear();
    relay_max_kbps_.store(0, std::memory_order_release);
    route_.clear();
}

void ClientWanConnector::start_attempt(int64_t now_us, UdpSocket &socket)
{
    retire_attempt();
    attempt_start_us_ = now_us;
    if (!force_relay_ && stun_.enabled()) {
        state_ = State::gathering_stun;
        stun_start_us_ = now_us;
        stun_.start_round(now_us, socket);
        return;
    }
    begin_grant_request(now_us, socket);
}

void ClientWanConnector::send_connect_req(int64_t now_us, UdpSocket &socket)
{
    SignalClientConnectReq req{};
    req.target_device_id = target_device_id_;
    req.force_relay = force_relay_;
    req.notify_busy = true;
    req.client_lan_candidates = build_reported_candidates();

    SignalHeader hdr{};
    hdr.version = kSignalProtocolVersion;
    hdr.op = SignalOp::client_connect_req;
    hdr.status = SignalStatus::ok;
    hdr.request_id = pending_req_id_;
    hdr.timestamp_ms = static_cast<uint64_t>(std::max<int64_t>(now_us / 1000, 1));
    const std::vector<uint8_t> body = encode_client_connect_req(req);
    const std::vector<uint8_t> wire = seal_signal_frame(hdr, body.data(), body.size(), auth_keys_.client_to_server);
    if (!wire.empty()) {
        socket.send_to(server_ep_, wire.data(), wire.size());
    }
    next_req_us_ = now_us + kConnectReqRetryUs;
}

void ClientWanConnector::send_relay_bind(int64_t now_us, UdpSocket &socket)
{
    RelayBindMsg msg{};
    msg.role = RelayRole::client;
    msg.bind_seq = bind_seq_++;
    msg.slot_token24 = slot_token24_;
    msg.timestamp_ms = static_cast<uint32_t>((now_us / 1000) & 0xFFFFFFFFull);
    uint8_t out[kRelayBindSize];
    write_relay_bind(msg, client_bind_key_, out);
    socket.send_to(relay_ep_, out, sizeof(out));
    next_bind_us_ = now_us + (relay_bound_ ? kRelayKeepaliveUs : kRelayBindRetryUs);
}

void ClientWanConnector::send_punch_probes(int64_t now_us, bool nominate, UdpSocket &socket)
{
    if (force_relay_ || host_candidates_.empty()) {
        return;
    }
    PunchPacket pkt{};
    pkt.is_ack = false;
    pkt.flags = nominate ? kPunchFlagNominate : 0;
    pkt.sequence = punch_seq_++;
    pkt.sent_time_us = now_us;
    uint8_t out[kPunchPacketSize];
    write_punch_packet(pkt, session_nonce_, out);
    if (nominate && have_best_direct_) {
        socket.send_to(best_direct_ep_, out, sizeof(out));
    } else {
        for (const Endpoint &cand : host_candidates_) {
            socket.send_to(cand, out, sizeof(out));
        }
    }
    next_punch_us_ = now_us + ((state_ == State::ready) ? kLatePunchIntervalUs : kPunchIntervalUs);
}

void ClientWanConnector::select_direct(const Endpoint &ep, int64_t now_us, UdpSocket &socket)
{
    const bool was_relay = (state_ == State::ready && route_.mode() == PF_CONN_RELAY);
    best_direct_ep_ = ep;
    have_best_direct_ = true;
    // 发两次提名包防单包丢失，让被控端同步原子切到直连路由。
    send_punch_probes(now_us, true, socket);
    send_punch_probes(now_us, true, socket);
    route_.set_direct(ep, logical_peer_);
    state_ = State::ready;
    if (was_relay) {
        upgraded_from_relay_ = true;
        log(PF_LOG_INFO, "session: live-upgraded path from 4B UDP relay to direct P2P %s (rtt=%.2f ms)",
            to_string(ep).c_str(), static_cast<double>(best_direct_rtt_us_) / 1000.0);
    } else {
        log(PF_LOG_INFO, "session: P2P hole-punch succeeded -> direct %s (rtt=%.2f ms)", to_string(ep).c_str(),
            static_cast<double>(best_direct_rtt_us_) / 1000.0);
    }
}

void ClientWanConnector::select_relay(int64_t now_us)
{
    (void)now_us;
    route_.set_relay(relay_ep_, kWireRelayC2H, slot_token24_, logical_peer_);
    state_ = State::ready;
    log(PF_LOG_INFO, "session: using 4B UDP relay %s (slot=%u, max_relay_kbps=%u)", to_string(relay_ep_).c_str(),
        slot_token24_, relay_max_kbps_.load(std::memory_order_relaxed));
}

bool ClientWanConnector::is_known_host_candidate(const Endpoint &ep) const
{
    return (have_best_direct_ && ep == best_direct_ep_) || endpoint_in_list(host_candidates_, ep);
}

void ClientWanConnector::tick(int64_t now_us, UdpSocket &socket)
{
    if (state_ == State::gathering_stun) {
        stun_.tick(now_us, socket);
        if (stun_.client_ready_to_dial(now_us) || (now_us - stun_start_us_ >= kClientStunGatherTimeoutUs)) {
            begin_grant_request(now_us, socket);
        }
        return;
    }

    if (state_ == State::requesting_grant) {
        if (now_us - attempt_start_us_ >= kConnectGrantTimeoutUs) {
            state_ = State::failed;
            error_result_ = PF_ERR_CONNECTION;
            error_message_ = "signaling server " + to_string(server_ep_)
                + " did not respond (verify server address, port, and server key)";
            return;
        }
        if (now_us >= next_req_us_) {
            send_connect_req(now_us, socket);
        }
        return;
    }

    if (state_ == State::probing) {
        const int64_t elapsed = now_us - grant_received_us_;
        const int64_t since_attempt = now_us - attempt_start_us_;
        if (!authenticated_ && !host_confirmed_offer_ && attempt_start_us_ > 0
            && post_grant_req_retries_ < kPostGrantConnectReqMaxRetries
            && since_attempt <= kPostGrantConnectReqMaxWindowUs && now_us >= next_req_us_) {
            ++post_grant_req_retries_;
            send_connect_req(now_us, socket);
        }
        if (now_us >= next_bind_us_) {
            send_relay_bind(now_us, socket);
        }
        if (!force_relay_ && elapsed >= punch_delay_us_ && now_us >= next_punch_us_) {
            send_punch_probes(now_us, false, socket);
        }
        if (force_relay_) {
            if (relay_bound_ || elapsed >= kRelayFallbackForceUs) {
                select_relay(now_us);
            }
        } else if (have_best_direct_) {
            select_direct(best_direct_ep_, now_us, socket);
        } else if ((elapsed >= kP2pHeadStartUs && relay_bound_) || elapsed >= kRelayFallbackForceUs) {
            select_relay(now_us);
        }
        return;
    }

    if (state_ == State::ready) {
        const int64_t elapsed = now_us - grant_received_us_;
        const int64_t since_attempt = now_us - attempt_start_us_;
        if (!authenticated_ && !host_confirmed_offer_ && attempt_start_us_ > 0
            && post_grant_req_retries_ < kPostGrantConnectReqMaxRetries
            && since_attempt <= kPostGrantConnectReqMaxWindowUs && now_us >= next_req_us_) {
            ++post_grant_req_retries_;
            send_connect_req(now_us, socket);
        }
        if (route_.mode() == PF_CONN_RELAY) {
            if (now_us >= next_bind_us_) {
                send_relay_bind(now_us, socket);
            }
            if (!force_relay_ && elapsed >= punch_delay_us_ && elapsed <= kLiveUpgradeWindowUs
                && now_us >= next_punch_us_) {
                send_punch_probes(now_us, false, socket);
            }
        }
    }
}

ClientWanConnector::InboundAction ClientWanConnector::on_datagram(const Endpoint &from, const uint8_t *data,
                                                                  size_t size, int64_t now_us, UdpSocket &socket,
                                                                  const uint8_t *&out_inner, size_t &out_inner_size)
{
    if (data == nullptr || size == 0) {
        return InboundAction::ignored;
    }

    // 0. STUN 反射地址响应（0x00..0x03，单端口复用）；拨号前收集齐即刻进入信令建连，迟到回包静默消费。
    bool stun_changed = false;
    if (stun_.on_datagram(from, data, size, now_us, stun_changed)) {
        if (state_ == State::gathering_stun && stun_.client_ready_to_dial(now_us)) {
            begin_grant_request(now_us, socket);
        }
        return InboundAction::consumed;
    }

    const uint8_t first = data[0];

    // 1. 信令回复（CONNECT_GRANT）
    if (first == kWireSignalFrame && from == server_ep_) {
        SignalHeader hdr{};
        std::vector<uint8_t> payload;
        if (!open_signal_frame(data, size, auth_keys_.server_to_client, hdr, payload)) {
            return InboundAction::consumed;
        }
        if (hdr.op == SignalOp::connect_grant && !authenticated_ && hdr.request_id == pending_req_id_) {
            const bool waiting = state_ == State::requesting_grant;
            if (hdr.status == SignalStatus::busy) {
                // A bare busy is only a reply to a still outstanding request.
                // A follow-up must match the selected offer as well as the attempt.
                uint64_t rejected = 0;
                if (!payload.empty() && !decode_busy_offer(payload.data(), payload.size(), rejected))
                    return InboundAction::consumed;
                if (!waiting && ((state_ != State::probing && state_ != State::ready) || !rejected || rejected != offer_id_))
                    return InboundAction::consumed;
                route_.clear();
                relay_max_kbps_.store(0, std::memory_order_release);
                state_ = State::failed;
                permanent_rejection_ = true;
                error_result_ = PF_ERR_BUSY;
                error_message_ = "remote host is busy";
                return InboundAction::consumed;
            }
            if (!waiting) return InboundAction::consumed;
            if (hdr.status != SignalStatus::ok) {
                state_ = State::failed;
                permanent_rejection_ = hdr.status == SignalStatus::offline || hdr.status == SignalStatus::auth_failed;
                error_result_ = hdr.status == SignalStatus::auth_failed ? PF_ERR_AUTH : PF_ERR_CONNECTION;
                error_message_ = std::string("signaling rejected connection to device ") + target_device_id_ + ": "
                    + signal_status_string(hdr.status);
                return InboundAction::consumed;
            }
            SignalConnectGrant grant{};
            if (!decode_connect_grant(payload.data(), payload.size(), grant) || !grant.offer_id
                || grant.host_device_id != target_device_id_) {
                return InboundAction::consumed;
            }
            logical_peer_ = peers_.next();
            if (logical_peer_ == Endpoint{}) {
                state_ = State::failed;
                permanent_rejection_ = true;
                error_result_ = PF_ERR_CONNECTION;
                error_message_ = "WAN logical peer namespace exhausted";
                return InboundAction::consumed;
            }
            offer_id_ = grant.offer_id;
            host_cert_fp_hex_ = bytes32_to_hex(grant.host_cert_fingerprint);
            session_nonce_ = grant.session_nonce;
            relay_ep_ = wire_to_endpoint(grant.relay_endpoint);
            if (grant.relay_endpoint.addr_be == 0) {
                relay_ep_.addr = server_ep_.addr;
            }
            slot_token24_ = grant.slot_token24;
            client_bind_key_ = grant.client_bind_key;
            host_candidates_.clear();
            for (const WireEndpoint &w : grant.host_candidates) {
                push_unique_endpoint(host_candidates_, wire_to_endpoint(w));
            }
            grant_received_us_ = now_us;
            post_grant_req_retries_ = 0;
            next_req_us_ = now_us + kConnectReqRetryUs;
            state_ = State::probing;
            log(PF_LOG_INFO, "session: received grant #%llu (relay=%s host_candidates=%s self_stun=%s)",
                static_cast<unsigned long long>(offer_id_), to_string(relay_ep_).c_str(),
                format_endpoint_list(host_candidates_).c_str(),
                format_wire_endpoint_list(stun_.candidates()).c_str());

            // T=0ms 并发预热中继槽位并启动 P2P 打洞（若未启用 force_relay 且无测试延迟）。
            send_relay_bind(now_us, socket);
            if (!force_relay_ && punch_delay_us_ == 0) {
                send_punch_probes(now_us, false, socket);
            } else {
                next_punch_us_ = now_us + punch_delay_us_;
            }
        }
        return InboundAction::consumed;
    }

    // 2. RelayBindAck (0x0B)
    if (first == kWireRelayBindAck && (state_ == State::probing || state_ == State::ready) && from == relay_ep_) {
        RelayBindAckMsg ack{};
        if (parse_relay_bind_ack(data, size, ack) && ack.slot_token24 == slot_token24_
            && ack.status == RelayBindStatus::ok) {
            relay_bound_ = true;
            next_bind_us_ = now_us + kRelayKeepaliveUs;
            relay_max_kbps_.store(ack.max_relay_kbps, std::memory_order_release);
            if (state_ == State::probing && force_relay_) {
                select_relay(now_us);
            }
        }
        return InboundAction::consumed;
    }

    // 3. P2P 打洞探测与确认（0x0C / 0x0D）
    if ((first == kWirePunchProbe || first == kWirePunchAck) && (state_ == State::probing || state_ == State::ready)) {
        PunchPacket pkt{};
        if (!parse_and_verify_punch_packet(data, size, session_nonce_, pkt)) {
            return InboundAction::consumed;
        }
        host_confirmed_offer_ = true;
        push_unique_endpoint(host_candidates_, from);
        if (!pkt.is_ack) {
            PunchPacket ack{};
            ack.is_ack = true;
            ack.flags = pkt.flags;
            ack.sequence = pkt.sequence;
            ack.sent_time_us = pkt.sent_time_us;
            uint8_t out[kPunchPacketSize];
            write_punch_packet(ack, session_nonce_, out);
            socket.send_to(from, out, sizeof(out));
        } else if (!force_relay_) {
            const int64_t rtt = std::max<int64_t>(now_us - pkt.sent_time_us, 1);
            if (!have_best_direct_ || rtt < best_direct_rtt_us_) {
                best_direct_rtt_us_ = rtt;
                best_direct_ep_ = from;
                have_best_direct_ = true;
            }
            if (state_ == State::probing || route_.mode() == PF_CONN_RELAY) {
                select_direct(best_direct_ep_, now_us, socket);
            }
        }
        return InboundAction::consumed;
    }

    // 4. 4 字节裸 UDP 中继数据帧（0x09 H2C）：脱去 4 字节头零拷贝交付内层 QUIC / 媒体包！
    if (first == kWireRelayH2C && state_ == State::ready && from == relay_ep_) {
        if (relay_payload(data, size, kWireRelayH2C, slot_token24_, out_inner, out_inner_size)) {
            host_confirmed_offer_ = true;
            return InboundAction::deliver_inner;
        }
        return InboundAction::consumed;
    }

    // 5. 直连 P2P 到达的内层 QUIC / 媒体包
    if (state_ == State::ready && !is_wan_packet_byte(first) && is_known_host_candidate(from)) {
        host_confirmed_offer_ = true;
        out_inner = data;
        out_inner_size = size;
        return InboundAction::deliver_inner;
    }

    return InboundAction::ignored;
}

} // namespace pf::net
