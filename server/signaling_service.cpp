#include "signaling_service.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace pf::srv {

namespace {

constexpr uint64_t kHostOfflineTimeoutMs = 45000;
constexpr uint64_t kHostTimestampWindowMs = 30000;
constexpr uint16_t kDefaultHeartbeatIntervalMs = 15000;
constexpr uint32_t kMaxSignalsPerIpPerSec = 40;

uint64_t now_epoch_sec()
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    return secs > 0 ? static_cast<uint64_t>(secs) : 0ull;
}

std::string bytes_to_hex(const uint8_t *data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

bool hex_to_bytes(std::string_view hex, uint8_t *out, size_t expected_bytes)
{
    if (hex.size() != expected_bytes * 2) {
        return false;
    }
    auto nib = [](char c, uint8_t &v) -> bool {
        if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0');
            return true;
        }
        if (c >= 'a' && c <= 'f') {
            v = static_cast<uint8_t>(c - 'a' + 10);
            return true;
        }
        if (c >= 'A' && c <= 'F') {
            v = static_cast<uint8_t>(c - 'A' + 10);
            return true;
        }
        return false;
    };
    for (size_t i = 0; i < expected_bytes; ++i) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        if (!nib(hex[i * 2], hi) || !nib(hex[i * 2 + 1], lo)) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::vector<pf::net::WireEndpoint> build_peer_candidate_list(const pf::net::WireEndpoint &observed_src,
                                                             const std::vector<pf::net::WireEndpoint> &reported)
{
    std::vector<pf::net::WireEndpoint> out;
    out.reserve(pf::net::kMaxWanCandidates);
    auto contains = [&](const pf::net::WireEndpoint &ep) {
        for (const auto &existing : out) {
            if (existing == ep) {
                return true;
            }
        }
        return false;
    };
    auto add_unique = [&](const pf::net::WireEndpoint &ep, size_t max_size) {
        if (!ep.valid() || out.size() >= max_size || contains(ep)) {
            return;
        }
        out.push_back(ep);
    };

    const bool reserve_observed = observed_src.valid();
    bool observed_in_reported = false;
    if (reserve_observed) {
        for (const auto &ep : reported) {
            if (ep == observed_src) {
                observed_in_reported = true;
                break;
            }
        }
    }
    const size_t reported_cap = (reserve_observed && !observed_in_reported)
        ? (pf::net::kMaxWanCandidates - 1)
        : pf::net::kMaxWanCandidates;

    // 1. 优先采用客户端/被控端通过 STUN 上报的公网反射候选，避免服务端 SNAT/代理分流污染 srflx；
    for (const auto &ep : reported) {
        if (pf::net::is_public_ipv4(ep.addr_be)) {
            add_unique(ep, reported_cap);
        }
    }
    // 2. 其次保留局域网直连候选；
    for (const auto &ep : reported) {
        if (!pf::net::is_public_ipv4(ep.addr_be)) {
            add_unique(ep, reported_cap);
        }
    }
    // 3. 将服务端 recvfrom 观测到的源端点作为备选追加到末尾（若未与上述候选重复），
    //    确保客户端 STUN 不可用或服务端直连无 SNAT 时仍能兜底打洞；全不通时两端自动回退中继。
    if (reserve_observed) {
        add_unique(observed_src, pf::net::kMaxWanCandidates);
    }
    return out;
}

} // namespace

SignalingService::SignalingService() = default;

bool SignalingService::init(const pf::net::ServerAuthKeys &auth_keys, const std::string &data_dir,
                            uint32_t public_relay_ipv4_be, AllocRelayFn alloc_relay, ReleaseRelayFn release_relay,
                            std::string &error)
{
    auth_keys_ = auth_keys;
    public_relay_ipv4_be_ = public_relay_ipv4_be;
    alloc_relay_ = std::move(alloc_relay);
    release_relay_ = std::move(release_relay);
    recent_nonce_set_.clear();
    recent_nonce_fifo_.clear();
    if (!pf::net::random_bytes_csprng(cookie_secret_.data(), cookie_secret_.size())) {
        error = "failed to generate stateless cookie secret";
        return false;
    }

    const std::filesystem::path dir = data_dir.empty() ? std::filesystem::path("data") : std::filesystem::path(data_dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    registry_path_ = (dir / "devices.tab").string();
    return load_registry(error);
}

void SignalingService::rotate_server_keys(const pf::net::ServerAuthKeys &new_keys)
{
    auth_keys_ = new_keys;
    online_hosts_.clear();
    pending_offers_.clear();
    recent_connect_grants_.clear();
    recent_nonce_set_.clear();
    recent_nonce_fifo_.clear();
    pf::net::random_bytes_csprng(cookie_secret_.data(), cookie_secret_.size());
}

bool SignalingService::load_registry(std::string &error)
{
    registry_.clear();
    std::error_code ec;
    if (!std::filesystem::exists(registry_path_, ec)) {
        return true;
    }
    std::ifstream in(registry_path_, std::ios::binary);
    if (!in) {
        error = "failed to open device registry: " + registry_path_;
        return false;
    }
    const uint64_t epoch_now = now_epoch_sec();
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::istringstream iss(line);
        std::string id;
        std::string pub_hex;
        std::string fp_hex;
        if (!(iss >> id >> pub_hex >> fp_hex)) {
            continue;
        }
        uint64_t last_seen = epoch_now;
        uint64_t parsed_ts = 0;
        if (iss >> parsed_ts && parsed_ts > 0) {
            last_seen = parsed_ts;
        }
        if (epoch_now > last_seen && (epoch_now - last_seen) > kDeviceInactiveEvictSec) {
            continue;
        }
        if (registry_.size() >= kMaxRegisteredDevices) {
            break;
        }
        RegisteredDevice dev{};
        if (id.size() < 9 || id.size() > 32
            || !hex_to_bytes(pub_hex, dev.pubkey_p256.data(), dev.pubkey_p256.size())
            || !hex_to_bytes(fp_hex, dev.cert_fingerprint.data(), dev.cert_fingerprint.size())) {
            continue;
        }
        dev.last_seen_epoch_sec = last_seen;
        registry_[id] = dev;
    }
    stats_.hosts_registered_total = registry_.size();
    return true;
}

bool SignalingService::save_registry()
{
    const std::string tmp_path = registry_path_ + ".tmp";
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out << "# playfast-server device ownership registry (device_id pubkey_p256_hex cert_fp_hex last_seen_epoch_sec)\n";
        for (const auto &kv : registry_) {
            out << kv.first << ' ' << bytes_to_hex(kv.second.pubkey_p256.data(), kv.second.pubkey_p256.size()) << ' '
                << bytes_to_hex(kv.second.cert_fingerprint.data(), kv.second.cert_fingerprint.size()) << ' '
                << kv.second.last_seen_epoch_sec << '\n';
        }
        out.flush();
        if (!out) {
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, registry_path_, ec);
    if (ec) {
        std::filesystem::remove(registry_path_, ec);
        std::filesystem::rename(tmp_path, registry_path_, ec);
    }
    return !ec;
}

bool SignalingService::evict_inactive_devices(uint64_t epoch_now)
{
    bool erased_any = false;
    for (auto it = registry_.begin(); it != registry_.end();) {
        if (online_hosts_.find(it->first) == online_hosts_.end() && epoch_now > it->second.last_seen_epoch_sec
            && (epoch_now - it->second.last_seen_epoch_sec) > kDeviceInactiveEvictSec) {
            it = registry_.erase(it);
            erased_any = true;
        } else {
            ++it;
        }
    }
    if (erased_any && registry_.bucket_count() > 1024 && registry_.bucket_count() > registry_.size() * 4) {
        registry_.rehash(0);
    }
    return erased_any;
}

bool SignalingService::ensure_registry_capacity(uint64_t epoch_now)
{
    if (registry_.size() < kMaxRegisteredDevices) {
        return true;
    }
    evict_inactive_devices(epoch_now);
    if (registry_.size() < kMaxRegisteredDevices) {
        return true;
    }
    // 仍达上限时淘汰一台最久未活跃的离线设备，确保内存有界且不影响当前在线主机。
    auto oldest = registry_.end();
    for (auto it = registry_.begin(); it != registry_.end(); ++it) {
        if (online_hosts_.find(it->first) != online_hosts_.end()) {
            continue;
        }
        if (oldest == registry_.end() || it->second.last_seen_epoch_sec < oldest->second.last_seen_epoch_sec) {
            oldest = it;
        }
    }
    if (oldest == registry_.end()) {
        return false;
    }
    registry_.erase(oldest);
    return true;
}

std::string SignalingService::allocate_free_device_id()
{
    // 优先分配 9 位纯数字（首位 1..9），若冲突极多则自动平滑升至 12 位纯数字。
    for (int attempt = 0; attempt < 256; ++attempt) {
        uint8_t rnd[8];
        pf::net::random_bytes_csprng(rnd, sizeof(rnd));
        uint64_t val = 0;
        for (uint8_t b : rnd) {
            val = (val << 8) | b;
        }
        char buf[16];
        if (attempt < 128) {
            const unsigned n = static_cast<unsigned>(100000000u + (val % 900000000u));
            std::snprintf(buf, sizeof(buf), "%09u", n);
        } else {
            const unsigned long long n = 100000000000ull + (val % 900000000000ull);
            std::snprintf(buf, sizeof(buf), "%012llu", n);
        }
        if (registry_.find(buf) == registry_.end()) {
            return buf;
        }
    }
    return "999999999999";
}

bool SignalingService::check_rate_limit(uint32_t ipv4_be, uint64_t now_ms)
{
    const uint64_t sec = now_ms / 1000ull;
    IpRateBucket &b = ip_rate_limits_[ipv4_be];
    if (b.window_sec != sec) {
        b.window_sec = sec;
        b.count = 1;
        return true;
    }
    if (++b.count > kMaxSignalsPerIpPerSec) {
        ++stats_.rate_limit_drops;
        return false;
    }
    return true;
}

void SignalingService::prune_expired_nonces(uint64_t now_ms)
{
    while (!recent_nonce_fifo_.empty()) {
        const uint64_t seen_ms = recent_nonce_fifo_.front().second;
        if (now_ms > seen_ms && (now_ms - seen_ms) > kNonceTtlMs) {
            recent_nonce_set_.erase(recent_nonce_fifo_.front().first);
            recent_nonce_fifo_.pop_front();
        } else {
            break;
        }
    }
}

bool SignalingService::check_and_record_nonce(const std::array<uint8_t, pf::net::kSignalNonceSize> &nonce,
                                              uint64_t now_ms)
{
    prune_expired_nonces(now_ms);

    NonceKey key{nonce};
    if (recent_nonce_set_.find(key) != recent_nonce_set_.end()) {
        ++stats_.replay_drops;
        return false;
    }
    if (recent_nonce_fifo_.size() >= kNonceCacheCapacity) {
        recent_nonce_set_.erase(recent_nonce_fifo_.front().first);
        recent_nonce_fifo_.pop_front();
    }
    recent_nonce_set_.insert(key);
    recent_nonce_fifo_.emplace_back(key, now_ms);
    return true;
}

void SignalingService::send_reply(const pf::net::WireEndpoint &to, const pf::net::SignalHeader &hdr,
                                  const std::vector<uint8_t> &body, const SendFn &send)
{
    const std::vector<uint8_t> wire =
        pf::net::seal_signal_frame(hdr, body.data(), body.size(), auth_keys_.server_to_client);
    if (!wire.empty()) {
        send(to, wire.data(), wire.size());
    }
}

void SignalingService::on_datagram(const pf::net::WireEndpoint &src, const uint8_t *data, size_t len, uint64_t now_ms,
                                   const SendFn &send)
{
    ++stats_.packets_received;

    // 第一道门禁：server_key AES-256-GCM 解密验签；不通过立刻 0 字节静默黑洞丢弃！
    pf::net::SignalHeader hdr{};
    std::vector<uint8_t> payload;
    std::array<uint8_t, pf::net::kSignalNonceSize> nonce{};
    if (!pf::net::open_signal_frame(data, len, auth_keys_.client_to_server, hdr, payload, &nonce)) {
        ++stats_.auth_drops_silent;
        return;
    }
    if (!check_and_record_nonce(nonce, now_ms)) {
        return;
    }
    if (!check_rate_limit(src.addr_be, now_ms)) {
        return;
    }

    const uint64_t cookie_bucket = now_ms / 30000ull; // 每 30 秒滚动一次无状态 Cookie 窗口

    switch (hdr.op) {
    case pf::net::SignalOp::host_hello: {
        pf::net::SignalHostHello msg{};
        if (!pf::net::decode_host_hello(payload.data(), payload.size(), msg)) {
            return;
        }
        pf::net::SignalServerChallenge ch{};
        ch.observed_srflx = src;
        pf::net::make_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, ch.cookie);

        pf::net::SignalHeader rh = hdr;
        rh.op = pf::net::SignalOp::server_challenge;
        rh.status = pf::net::SignalStatus::ok;
        send_reply(src, rh, pf::net::encode_server_challenge(ch), send);
        return;
    }

    case pf::net::SignalOp::host_register: {
        pf::net::SignalHostRegister msg{};
        if (!pf::net::decode_host_register(payload.data(), payload.size(), msg)) {
            return;
        }
        if (!pf::net::verify_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, msg.cookie)) {
            // Cookie 过期或来源变化：直接重发新挑战让被控端重签。
            pf::net::SignalServerChallenge ch{};
            ch.observed_srflx = src;
            pf::net::make_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, ch.cookie);
            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::server_challenge;
            rh.status = pf::net::SignalStatus::ok;
            send_reply(src, rh, pf::net::encode_server_challenge(ch), send);
            return;
        }
        if (!pf::net::verify_host_registration(msg.pubkey_p256, msg.device_id, msg.cert_fingerprint, msg.cookie,
                                               hdr.timestamp_ms, msg.ecdsa_signature.data(),
                                               msg.ecdsa_signature.size())) {
            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::host_register_ack;
            rh.status = pf::net::SignalStatus::auth_failed;
            send_reply(src, rh, {}, send);
            return;
        }

        std::string final_id = msg.device_id;
        pf::net::SignalStatus ack_status = pf::net::SignalStatus::ok;
        bool registry_changed = false;
        const uint64_t epoch_now = now_epoch_sec();

        auto it = registry_.find(msg.device_id);
        if (it == registry_.end()) {
            if (!ensure_registry_capacity(epoch_now)) {
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::host_register_ack;
                rh.status = pf::net::SignalStatus::internal_error;
                send_reply(src, rh, {}, send);
                return;
            }
            registry_[msg.device_id] = RegisteredDevice{msg.pubkey_p256, msg.cert_fingerprint, epoch_now};
            registry_changed = true;
        } else if (it->second.pubkey_p256 != msg.pubkey_p256) {
            // 该设备 ID 已归属于另一台机器的公钥！
            if (!msg.allow_reassign) {
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::host_register_ack;
                rh.status = pf::net::SignalStatus::auth_failed;
                send_reply(src, rh, {}, send);
                return;
            }
            if (!ensure_registry_capacity(epoch_now)) {
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::host_register_ack;
                rh.status = pf::net::SignalStatus::internal_error;
                send_reply(src, rh, {}, send);
                return;
            }
            final_id = allocate_free_device_id();
            registry_[final_id] = RegisteredDevice{msg.pubkey_p256, msg.cert_fingerprint, epoch_now};
            ack_status = pf::net::SignalStatus::id_reassigned;
            registry_changed = true;
            ++stats_.id_reassignments;
        } else {
            it->second.last_seen_epoch_sec = epoch_now;
            if (it->second.cert_fingerprint != msg.cert_fingerprint) {
                it->second.cert_fingerprint = msg.cert_fingerprint;
                registry_changed = true;
            }
        }

        if (registry_changed) {
            save_registry();
            stats_.hosts_registered_total = registry_.size();
        }

        OnlineHost host{};
        host.device_id = final_id;
        host.registration = next_registration_++;
        host.srflx = src;
        host.lan_candidates = msg.lan_candidates;
        host.cert_fingerprint = msg.cert_fingerprint;
        pf::net::random_bytes_csprng(host.host_token.data(), host.host_token.size());
        host.last_seen_ms = now_ms;
        host.latest_host_ts_ms = hdr.timestamp_ms;
        online_hosts_[final_id] = host;

        pf::net::SignalHostRegisterAck ack{};
        ack.assigned_device_id = final_id;
        ack.observed_srflx = src;
        ack.heartbeat_interval_ms = kDefaultHeartbeatIntervalMs;
        ack.host_token = host.host_token;

        pf::net::SignalHeader rh = hdr;
        rh.op = pf::net::SignalOp::host_register_ack;
        rh.status = ack_status;
        send_reply(src, rh, pf::net::encode_host_register_ack(ack), send);
        return;
    }

    case pf::net::SignalOp::host_heartbeat: {
        pf::net::SignalHostHeartbeat msg{};
        if (!pf::net::decode_and_verify_host_heartbeat(payload.data(), payload.size(), msg, nullptr)) {
            return;
        }
        auto it = online_hosts_.find(msg.device_id);
        pf::net::SignalHostHeartbeatAck ack{};
        ack.observed_srflx = src;
        if (it == online_hosts_.end()
            || !pf::net::decode_and_verify_host_heartbeat(payload.data(), payload.size(), msg, &it->second.host_token)) {
            ack.need_reregister = true;
        } else {
            if (it->second.latest_host_ts_ms > kHostTimestampWindowMs
                && hdr.timestamp_ms < it->second.latest_host_ts_ms - kHostTimestampWindowMs) {
                ++stats_.replay_drops;
                return;
            }
            if (hdr.timestamp_ms > it->second.latest_host_ts_ms) {
                it->second.latest_host_ts_ms = hdr.timestamp_ms;
            }
            it->second.srflx = src;
            it->second.lan_candidates = msg.lan_candidates;
            it->second.last_seen_ms = now_ms;
            auto rit = registry_.find(msg.device_id);
            if (rit != registry_.end()) {
                rit->second.last_seen_epoch_sec = now_epoch_sec();
            }
            ack.need_reregister = false;
        }
        pf::net::SignalHeader rh = hdr;
        rh.op = pf::net::SignalOp::host_heartbeat_ack;
        rh.status = pf::net::SignalStatus::ok;
        send_reply(src, rh, pf::net::encode_host_heartbeat_ack(ack), send);
        return;
    }

    case pf::net::SignalOp::client_connect_req: {
        pf::net::SignalClientConnectReq req{};
        if (!pf::net::decode_client_connect_req(payload.data(), payload.size(), req)) {
            return;
        }
        auto it = online_hosts_.find(req.target_device_id);
        if (it == online_hosts_.end() || (now_ms > it->second.last_seen_ms && now_ms - it->second.last_seen_ms > kHostOfflineTimeoutMs)) {
            if (it != online_hosts_.end()) {
                online_hosts_.erase(it);
            }
            ++stats_.connect_offline;
            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::connect_grant;
            rh.status = pf::net::SignalStatus::offline;
            send_reply(src, rh, {}, send);
            return;
        }

        const OnlineHost &host = it->second;

        // v2 keeps the request ID across retransmissions, but changes it on
        // redial even when the UDP endpoint and requested path are identical.
        const ConnectDedupKey dedup_key{src.addr_be, src.port_be, host.device_id};
        auto dit = recent_connect_grants_.find(dedup_key);
        const auto live = [now_ms](uint64_t created) {
            return now_ms >= created && now_ms - created <= kConnectGrantDedupTtlMs;
        };
        if (dit != recent_connect_grants_.end()) {
            const CachedConnectGrant &cached = dit->second;
            const bool current = live(cached.created_ms) && cached.registration == host.registration;
            if (hdr.request_id == cached.request_id) {
                if (!current) {
                    // v2 clients never reuse request_id for a new dial. A late retransmission whose dedup
                    // window expired or crossed a host re-registration must NOT allocate a ghost offer_id.
                    if (cached.busy) {
                        auto response = hdr;
                        response.op = pf::net::SignalOp::connect_grant;
                        response.status = pf::net::SignalStatus::busy;
                        const auto busy_body = (cached.notify_busy && cached.offer_id != 0)
                            ? pf::net::encode_busy_offer(cached.offer_id)
                            : std::vector<uint8_t>{};
                        send_reply(src, response, busy_body, send);
                    }
                    return;
                }
                if (cached.force_relay != req.force_relay || cached.notify_busy != req.notify_busy) return;
                if (cached.busy) {
                    // The previous slot was released. Never send its old
                    // connect grant during the request deduplication window.
                    auto response = hdr;
                    response.op = pf::net::SignalOp::connect_grant;
                    response.status = pf::net::SignalStatus::busy;
                    const auto busy_body = (cached.notify_busy && cached.offer_id != 0)
                        ? pf::net::encode_busy_offer(cached.offer_id)
                        : std::vector<uint8_t>{};
                    send_reply(src, response, busy_body, send);
                    return;
                }
                if (auto it_pending = pending_offers_.find(cached.offer.offer_id); it_pending != pending_offers_.end()) {
                    pf::net::SignalHeader oh{};
                    oh.version = pf::net::kSignalProtocolVersion;
                    oh.op = pf::net::SignalOp::session_offer;
                    oh.status = pf::net::SignalStatus::ok;
                    oh.request_id = hdr.request_id;
                    oh.timestamp_ms = now_ms;
                    send_reply(host.srflx, oh, pf::net::encode_session_offer(cached.offer, host.host_token), send);
                }
                pf::net::SignalHeader gh = hdr;
                gh.op = pf::net::SignalOp::connect_grant;
                gh.status = pf::net::SignalStatus::ok;
                send_reply(src, gh, pf::net::encode_connect_grant(cached.grant), send);
                return;
            }
            for (const auto &[id, created] : cached.retired) {
                (void)created;
                if (id == hdr.request_id) return;
            }
            if (current) {
                size_t live_ids = 0;
                for (const auto &[id, created] : cached.retired) {
                    if (!live(created)) continue;
                    ++live_ids;
                }
                // Hard bound even if the per-IP rate table is reset. Never
                // evict a live ID to make room for another attempt.
                if (live_ids >= 512) {
                    ++stats_.rate_limit_drops;
                    return;
                }
            }
        }

        RelayAllocation alloc{};
        if (!alloc_relay_ || !alloc_relay_(alloc)) {
            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::connect_grant;
            rh.status = pf::net::SignalStatus::internal_error;
            send_reply(src, rh, {}, send);
            return;
        }

        const uint64_t offer_id = next_offer_id_++;
        std::array<uint8_t, 16> session_nonce{};
        pf::net::random_bytes_csprng(session_nonce.data(), session_nonce.size());

        pf::net::WireEndpoint relay_ep{};
        relay_ep.addr_be = public_relay_ipv4_be_;
        relay_ep.port_be = alloc.relay_port;

        PendingOffer pending{};
        pending.offer_id = offer_id;
        pending.host_device_id = host.device_id;
        pending.registration = host.registration;
        pending.client = src;
        pending.request_id = hdr.request_id;
        pending.notify_busy = req.notify_busy;
        pending.worker_index = alloc.worker_index;
        pending.slot_token24 = alloc.slot_token24;
        pending.created_ms = now_ms;
        pending_offers_[offer_id] = pending;

        // 1. 立即通知被控端启动并发打洞 + 中继槽位绑定
        pf::net::SignalSessionOffer offer{};
        offer.offer_id = offer_id;
        offer.session_nonce = session_nonce;
        offer.relay_endpoint = relay_ep;
        offer.slot_token24 = alloc.slot_token24;
        offer.force_relay = req.force_relay;
        offer.host_bind_key = alloc.host_bind_key;
        offer.client_candidates = build_peer_candidate_list(src, req.client_lan_candidates);

        pf::net::SignalHeader oh{};
        oh.version = pf::net::kSignalProtocolVersion;
        oh.op = pf::net::SignalOp::session_offer;
        oh.status = pf::net::SignalStatus::ok;
        oh.request_id = hdr.request_id;
        oh.timestamp_ms = now_ms;
        send_reply(host.srflx, oh, pf::net::encode_session_offer(offer, host.host_token), send);

        // 2. 同步回复控制端 CONNECT_GRANT（含被控端持久证书指纹、候选地址、session_nonce 与中继凭证）
        pf::net::SignalConnectGrant grant{};
        grant.offer_id = offer_id;
        grant.host_device_id = host.device_id;
        grant.host_cert_fingerprint = host.cert_fingerprint;
        grant.session_nonce = session_nonce;
        grant.relay_endpoint = relay_ep;
        grant.slot_token24 = alloc.slot_token24;
        grant.force_relay = req.force_relay;
        grant.client_bind_key = alloc.client_bind_key;
        grant.host_candidates = build_peer_candidate_list(host.srflx, host.lan_candidates);

        pf::net::SignalHeader gh = hdr;
        gh.op = pf::net::SignalOp::connect_grant;
        gh.status = pf::net::SignalStatus::ok;
        send_reply(src, gh, pf::net::encode_connect_grant(grant), send);
        if (dit != recent_connect_grants_.end() || recent_connect_grants_.size() < 4096) {
            CachedConnectGrant cached{};
            // Do not discard a valid cache entry until allocation succeeds.
            // Per-source rate limiting bounds this list within the 10 s TTL.
            if (dit != recent_connect_grants_.end() && dit->second.registration == host.registration
                && live(dit->second.created_ms)) {
                cached.retired = std::move(dit->second.retired);
                std::erase_if(cached.retired, [&](const auto &item) { return !live(item.second); });
                cached.retired.emplace_back(dit->second.request_id, dit->second.created_ms);
            }
            cached.created_ms = now_ms;
            cached.registration = host.registration;
            cached.request_id = hdr.request_id;
            cached.offer_id = offer_id;
            cached.notify_busy = req.notify_busy;
            cached.force_relay = req.force_relay;
            cached.offer = offer;
            cached.grant = grant;
            recent_connect_grants_[dedup_key] = std::move(cached);
        }
        ++stats_.connect_grants;
        return;
    }

    case pf::net::SignalOp::session_offer_ack: {
        pf::net::SignalSessionOfferAck ack{};
        if (!pf::net::decode_and_verify_session_offer_ack(payload.data(), payload.size(), ack, nullptr)) {
            return;
        }
        auto hit = online_hosts_.find(ack.device_id);
        if (hit == online_hosts_.end()
            || !pf::net::decode_and_verify_session_offer_ack(payload.data(), payload.size(), ack,
                                                             &hit->second.host_token)) {
            return;
        }
        if (hit->second.latest_host_ts_ms > kHostTimestampWindowMs
            && hdr.timestamp_ms < hit->second.latest_host_ts_ms - kHostTimestampWindowMs) {
            ++stats_.replay_drops;
            return;
        }
        if (hdr.timestamp_ms > hit->second.latest_host_ts_ms) {
            hit->second.latest_host_ts_ms = hdr.timestamp_ms;
        }
        auto oit = pending_offers_.find(ack.offer_id);
        if (oit != pending_offers_.end() && oit->second.host_device_id == ack.device_id
            && oit->second.registration == hit->second.registration) {
            if (!ack.accepted) {
                const auto &pending = oit->second;
                const ConnectDedupKey key{pending.client.addr_be, pending.client.port_be, pending.host_device_id};
                auto cached = recent_connect_grants_.find(key);
                if (cached != recent_connect_grants_.end() && cached->second.offer_id == ack.offer_id) {
                    cached->second.busy = true;
                    cached->second.offer = {};
                    cached->second.grant = {};
                }
                if (release_relay_) release_relay_(pending.worker_index, pending.slot_token24);
                if (pending.notify_busy) {
                    // The original grant may already be in flight. Correlate
                    // using the stored client request, not the host ACK header.
                    const pf::net::SignalHeader busy{pf::net::kSignalProtocolVersion, pf::net::SignalOp::connect_grant,
                        pf::net::SignalStatus::busy, pending.request_id, now_ms};
                    send_reply(pending.client, busy, pf::net::encode_busy_offer(pending.offer_id), send);
                }
            }
            pending_offers_.erase(oit);
        }
        return;
    }

    default:
        return;
    }
}

void SignalingService::tick(uint64_t now_ms)
{
    if (now_ms - last_cleanup_ms_ < 5000) {
        return;
    }
    last_cleanup_ms_ = now_ms;

    for (auto it = online_hosts_.begin(); it != online_hosts_.end();) {
        if (now_ms > it->second.last_seen_ms && now_ms - it->second.last_seen_ms > kHostOfflineTimeoutMs) {
            it = online_hosts_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = pending_offers_.begin(); it != pending_offers_.end();) {
        if (now_ms > it->second.created_ms && now_ms - it->second.created_ms > 30000) {
            it = pending_offers_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = recent_connect_grants_.begin(); it != recent_connect_grants_.end();) {
        if (now_ms > it->second.created_ms && now_ms - it->second.created_ms > kConnectGrantDedupTtlMs) {
            it = recent_connect_grants_.erase(it);
        } else {
            ++it;
        }
    }
    if (ip_rate_limits_.size() > 8192) {
        ip_rate_limits_.clear();
    }
    prune_expired_nonces(now_ms);

    if (now_ms >= last_registry_sweep_ms_ && (now_ms - last_registry_sweep_ms_) >= kRegistrySweepIntervalMs) {
        last_registry_sweep_ms_ = now_ms;
        if (evict_inactive_devices(now_epoch_sec())) {
            save_registry();
            stats_.hosts_registered_total = registry_.size();
        }
    }
}

SignalingStats SignalingService::stats() const
{
    SignalingStats s = stats_;
    s.hosts_online = online_hosts_.size();
    return s;
}

} // namespace pf::srv
