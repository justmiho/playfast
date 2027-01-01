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

std::string format_ipv4_only(uint32_t addr_be)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (addr_be >> 24) & 0xFFu, (addr_be >> 16) & 0xFFu,
                  (addr_be >> 8) & 0xFFu, addr_be & 0xFFu);
    return buf;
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
    const size_t reported_cap = (reserve_observed && !observed_in_reported) ? (pf::net::kMaxWanCandidates - 1)
                                                                           : pf::net::kMaxWanCandidates;

    for (const auto &ep : reported) {
        if (pf::net::is_public_ipv4(ep.addr_be)) {
            add_unique(ep, reported_cap);
        }
    }
    for (const auto &ep : reported) {
        if (!pf::net::is_public_ipv4(ep.addr_be)) {
            add_unique(ep, reported_cap);
        }
    }
    if (reserve_observed) {
        add_unique(observed_src, pf::net::kMaxWanCandidates);
    }
    return out;
}

struct DeferredOnlineNotice {
    std::string device_id;
    bool online = false;
    bool busy = false;
    std::string ip;
};

} // namespace

SignalingService::SignalingService() = default;

bool SignalingService::init(const pf::net::ServerAuthKeys &auth_keys, const std::string &data_dir,
                            uint32_t public_relay_ipv4_be, AllocRelayFn alloc_relay, ReleaseRelayFn release_relay,
                            std::string &error)
{
    std::lock_guard<std::mutex> lock(mu_);
    auth_keys_ = auth_keys;
    auth_store_ = nullptr;
    rated_alloc_relay_ = nullptr;
    allow_legacy_v2_ = true;
    public_relay_ipv4_be_ = public_relay_ipv4_be;
    alloc_relay_ = std::move(alloc_relay);
    release_relay_ = std::move(release_relay);
    online_hosts_.clear();
    pending_offers_.clear();
    active_grants_.clear();
    recent_connect_grants_.clear();
    recent_nonce_set_.clear();
    recent_nonce_fifo_.clear();
    if (!pf::net::random_bytes_csprng(cookie_secret_.data(), cookie_secret_.size())) {
        error = "failed to generate stateless cookie secret";
        return false;
    }

    const std::filesystem::path dir =
        data_dir.empty() ? std::filesystem::path("data") : std::filesystem::path(data_dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    registry_path_ = (dir / "devices.tab").string();
    return load_registry_locked(error);
}

void SignalingService::attach_auth_store(AuthStore *auth_store, AllocRelayRatedFn rated_alloc_relay,
                                         bool allow_legacy_v2)
{
    std::lock_guard<std::mutex> lock(mu_);
    auth_store_ = auth_store;
    rated_alloc_relay_ = std::move(rated_alloc_relay);
    allow_legacy_v2_ = allow_legacy_v2;
}

void SignalingService::rotate_server_keys(const pf::net::ServerAuthKeys &new_keys)
{
    std::lock_guard<std::mutex> lock(mu_);
    auth_keys_ = new_keys;
    online_hosts_.clear();
    pending_offers_.clear();
    active_grants_.clear();
    recent_connect_grants_.clear();
    recent_nonce_set_.clear();
    recent_nonce_fifo_.clear();
    pf::net::random_bytes_csprng(cookie_secret_.data(), cookie_secret_.size());
}

bool SignalingService::load_registry_locked(std::string &error)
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

bool SignalingService::save_registry_locked()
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

bool SignalingService::evict_inactive_devices_locked(uint64_t epoch_now)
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

bool SignalingService::ensure_registry_capacity_locked(uint64_t epoch_now)
{
    if (registry_.size() < kMaxRegisteredDevices) {
        return true;
    }
    evict_inactive_devices_locked(epoch_now);
    if (registry_.size() < kMaxRegisteredDevices) {
        return true;
    }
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

std::string SignalingService::allocate_free_device_id_locked(
    const std::function<bool(std::string_view)> &extra_conflict_check)
{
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
        if (registry_.find(buf) == registry_.end() && (!extra_conflict_check || !extra_conflict_check(buf))) {
            return buf;
        }
    }
    return "999999999999";
}

bool SignalingService::check_rate_limit_locked(uint32_t ipv4_be, uint64_t now_ms)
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

void SignalingService::prune_expired_nonces_locked(uint64_t now_ms)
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

bool SignalingService::check_and_record_nonce_locked(uint64_t cred_id,
                                                     const std::array<uint8_t, pf::net::kSignalNonceSize> &nonce,
                                                     uint64_t now_ms)
{
    prune_expired_nonces_locked(now_ms);

    NonceKey key{cred_id, nonce};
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

void SignalingService::send_reply_with_keys(const pf::net::WireEndpoint &to, const pf::net::SignalHeader &hdr,
                                            const std::vector<uint8_t> &body, const pf::net::ServerAuthKeys &keys,
                                            const SendFn &send)
{
    const std::vector<uint8_t> wire = pf::net::seal_signal_frame_for_keys(hdr, body.data(), body.size(), keys, false);
    if (!wire.empty()) {
        send(to, wire.data(), wire.size());
    }
}

void SignalingService::on_datagram(const pf::net::WireEndpoint &src, const uint8_t *data, size_t len, uint64_t now_ms,
                                   const SendFn &send)
{
    // 为遵守严格锁序（AuthStore::mu_ -> SignalingService::mu_），先在不持本锁的情况下完成 AuthStore 凭据查询。
    AuthStore *store_ptr = nullptr;
    bool allow_v2 = true;
    pf::net::ServerAuthKeys legacy_keys{};
    {
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.packets_received;
        store_ptr = auth_store_;
        allow_v2 = allow_legacy_v2_;
        legacy_keys = auth_keys_;
    }

    pf::net::SignalHeader hdr{};
    std::vector<uint8_t> payload;
    std::array<uint8_t, pf::net::kSignalNonceSize> nonce{};
    pf::net::ServerAuthKeys pkt_keys{};
    SignalCredAuthInfo cred_info{};
    bool authenticated_v3 = false;
    bool authenticated = false;

    uint64_t peeked_cid = 0;
    if (store_ptr != nullptr && pf::net::peek_signal_v3_cred_id(data, len, peeked_cid)) {
        if (store_ptr->lookup_signal_credential(peeked_cid, cred_info)) {
            if (pf::net::open_signal_frame_v3(data, len, peeked_cid, cred_info.keys.client_to_server, hdr, payload,
                                              &nonce)) {
                pkt_keys = cred_info.keys;
                authenticated_v3 = true;
                authenticated = true;
            }
        }
    }

    if (!authenticated && allow_v2) {
        if (pf::net::open_signal_frame(data, len, legacy_keys.client_to_server, hdr, payload, &nonce)) {
            pkt_keys = legacy_keys;
            authenticated = true;
        }
    }

    if (!authenticated) {
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.auth_drops_silent;
        return;
    }

    // 若稍后处理 host_register 需要检查 AuthStore 是否已被其他公钥占用某 ID，先在锁外预解析以便调用 AuthStore。
    pf::net::SignalHostRegister parsed_reg{};
    bool reg_decoded = false;
    bool reg_id_claimed_in_store = false;
    if (hdr.op == pf::net::SignalOp::host_register) {
        reg_decoded = pf::net::decode_host_register(payload.data(), payload.size(), parsed_reg);
        if (reg_decoded && store_ptr != nullptr) {
            reg_id_claimed_in_store =
                store_ptr->is_device_id_claimed_by_other_pubkey(parsed_reg.device_id, parsed_reg.pubkey_p256);
        }
    }

    std::vector<DeferredOnlineNotice> notices;
    {
        std::lock_guard<std::mutex> lock(mu_);

        if (!check_and_record_nonce_locked(pkt_keys.cred_id, nonce, now_ms)) {
            return;
        }
        if (!check_rate_limit_locked(src.addr_be, now_ms)) {
            return;
        }

        const uint64_t cookie_bucket = now_ms / 30000ull;

        switch (hdr.op) {
        case pf::net::SignalOp::host_hello: {
            pf::net::SignalHostHello msg{};
            if (!pf::net::decode_host_hello(payload.data(), payload.size(), msg)) {
                return;
            }
            if (authenticated_v3 && cred_info.kind == SignalCredKind::host_device
                && msg.pubkey_p256 != cred_info.bound_pubkey_p256) {
                return;
            }
            pf::net::SignalServerChallenge ch{};
            ch.observed_srflx = src;
            pf::net::make_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, ch.cookie);

            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::server_challenge;
            rh.status = pf::net::SignalStatus::ok;
            send_reply_with_keys(src, rh, pf::net::encode_server_challenge(ch), pkt_keys, send);
            return;
        }

        case pf::net::SignalOp::host_register: {
            if (!reg_decoded) {
                return;
            }
            const pf::net::SignalHostRegister &msg = parsed_reg;
            if (!pf::net::verify_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, msg.cookie)) {
                pf::net::SignalServerChallenge ch{};
                ch.observed_srflx = src;
                pf::net::make_stateless_cookie(cookie_secret_, src, msg.device_id, cookie_bucket, ch.cookie);
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::server_challenge;
                rh.status = pf::net::SignalStatus::ok;
                send_reply_with_keys(src, rh, pf::net::encode_server_challenge(ch), pkt_keys, send);
                return;
            }
            if (!pf::net::verify_host_registration(msg.pubkey_p256, msg.device_id, msg.cert_fingerprint, msg.cookie,
                                                   hdr.timestamp_ms, msg.ecdsa_signature.data(),
                                                   msg.ecdsa_signature.size())) {
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::host_register_ack;
                rh.status = pf::net::SignalStatus::auth_failed;
                send_reply_with_keys(src, rh, {}, pkt_keys, send);
                return;
            }

            if (authenticated_v3 && cred_info.kind == SignalCredKind::host_device) {
                // 设备级无人值守凭据必须严格匹配绑定时的 ECDSA P-256 公钥！
                if (msg.pubkey_p256 != cred_info.bound_pubkey_p256) {
                    pf::net::SignalHeader rh = hdr;
                    rh.op = pf::net::SignalOp::host_register_ack;
                    rh.status = pf::net::SignalStatus::auth_failed;
                    send_reply_with_keys(src, rh, {}, pkt_keys, send);
                    return;
                }
            }

            std::string final_id = msg.device_id;
            pf::net::SignalStatus ack_status = pf::net::SignalStatus::ok;
            bool registry_changed = false;
            const uint64_t epoch_now = now_epoch_sec();

            if (authenticated_v3 && cred_info.kind == SignalCredKind::host_device
                && !cred_info.bound_device_id.empty()) {
                final_id = cred_info.bound_device_id;
                if (final_id != msg.device_id) {
                    ack_status = pf::net::SignalStatus::id_reassigned;
                    ++stats_.id_reassignments;
                }
                registry_[final_id] = RegisteredDevice{msg.pubkey_p256, msg.cert_fingerprint, epoch_now};
                registry_changed = true;
            } else {
                auto it = registry_.find(msg.device_id);
                const bool conflict =
                    reg_id_claimed_in_store || (it != registry_.end() && it->second.pubkey_p256 != msg.pubkey_p256);

                if (!conflict && it == registry_.end()) {
                    if (!ensure_registry_capacity_locked(epoch_now)) {
                        pf::net::SignalHeader rh = hdr;
                        rh.op = pf::net::SignalOp::host_register_ack;
                        rh.status = pf::net::SignalStatus::internal_error;
                        send_reply_with_keys(src, rh, {}, pkt_keys, send);
                        return;
                    }
                    registry_[msg.device_id] = RegisteredDevice{msg.pubkey_p256, msg.cert_fingerprint, epoch_now};
                    registry_changed = true;
                } else if (conflict) {
                    if (!msg.allow_reassign) {
                        pf::net::SignalHeader rh = hdr;
                        rh.op = pf::net::SignalOp::host_register_ack;
                        rh.status = pf::net::SignalStatus::auth_failed;
                        send_reply_with_keys(src, rh, {}, pkt_keys, send);
                        return;
                    }
                    if (!ensure_registry_capacity_locked(epoch_now)) {
                        pf::net::SignalHeader rh = hdr;
                        rh.op = pf::net::SignalOp::host_register_ack;
                        rh.status = pf::net::SignalStatus::internal_error;
                        send_reply_with_keys(src, rh, {}, pkt_keys, send);
                        return;
                    }
                    final_id = allocate_free_device_id_locked(nullptr);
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
            }

            if (registry_changed) {
                save_registry_locked();
                stats_.hosts_registered_total = registry_.size();
            }

            OnlineHost host{};
            host.device_id = final_id;
            host.registration = next_registration_++;
            if (authenticated_v3) {
                host.owner_user_id = cred_info.user_id;
                host.owner_username = cred_info.username;
                host.effective_max_kbps = cred_info.effective_max_kbps;
            }
            host.signal_keys = pkt_keys;
            host.srflx = src;
            host.lan_candidates = msg.lan_candidates;
            host.cert_fingerprint = msg.cert_fingerprint;
            pf::net::random_bytes_csprng(host.host_token.data(), host.host_token.size());
            host.connected_epoch_sec = epoch_now;
            host.last_seen_epoch_sec = epoch_now;
            host.last_seen_ms = now_ms;
            host.latest_host_ts_ms = hdr.timestamp_ms;
            online_hosts_[final_id] = host;

            if (store_ptr != nullptr) {
                notices.push_back(DeferredOnlineNotice{final_id, true, false, format_ipv4_only(src.addr_be)});
            }

            pf::net::SignalHostRegisterAck ack{};
            ack.assigned_device_id = final_id;
            ack.observed_srflx = src;
            ack.heartbeat_interval_ms = kDefaultHeartbeatIntervalMs;
            ack.host_token = host.host_token;

            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::host_register_ack;
            rh.status = ack_status;
            send_reply_with_keys(src, rh, pf::net::encode_host_register_ack(ack), pkt_keys, send);
            break;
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
                || !pf::net::decode_and_verify_host_heartbeat(payload.data(), payload.size(), msg,
                                                              &it->second.host_token)) {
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
                it->second.signal_keys = pkt_keys;
                if (authenticated_v3) {
                    it->second.effective_max_kbps = cred_info.effective_max_kbps;
                }
                it->second.last_seen_ms = now_ms;
                it->second.last_seen_epoch_sec = now_epoch_sec();
                auto rit = registry_.find(msg.device_id);
                if (rit != registry_.end()) {
                    rit->second.last_seen_epoch_sec = it->second.last_seen_epoch_sec;
                }
                ack.need_reregister = false;
            }
            pf::net::SignalHeader rh = hdr;
            rh.op = pf::net::SignalOp::host_heartbeat_ack;
            rh.status = pf::net::SignalStatus::ok;
            send_reply_with_keys(src, rh, pf::net::encode_host_heartbeat_ack(ack), pkt_keys, send);
            return;
        }

        case pf::net::SignalOp::client_connect_req: {
            pf::net::SignalClientConnectReq req{};
            if (!pf::net::decode_client_connect_req(payload.data(), payload.size(), req)) {
                return;
            }
            auto it = online_hosts_.find(req.target_device_id);
            if (it == online_hosts_.end()
                || (now_ms > it->second.last_seen_ms && now_ms - it->second.last_seen_ms > kHostOfflineTimeoutMs)) {
                if (it != online_hosts_.end()) {
                    if (store_ptr != nullptr) {
                        notices.push_back(DeferredOnlineNotice{it->first, false, false, ""});
                    }
                    online_hosts_.erase(it);
                }
                ++stats_.connect_offline;
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::connect_grant;
                rh.status = pf::net::SignalStatus::offline;
                send_reply_with_keys(src, rh, {}, pkt_keys, send);
                break;
            }

            const OnlineHost &host = it->second;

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
                        if (cached.busy) {
                            auto response = hdr;
                            response.op = pf::net::SignalOp::connect_grant;
                            response.status = pf::net::SignalStatus::busy;
                            const auto busy_body = (cached.notify_busy && cached.offer_id != 0)
                                ? pf::net::encode_busy_offer(cached.offer_id)
                                : std::vector<uint8_t>{};
                            send_reply_with_keys(src, response, busy_body, pkt_keys, send);
                        }
                        return;
                    }
                    if (cached.force_relay != req.force_relay || cached.notify_busy != req.notify_busy) {
                        return;
                    }
                    if (cached.busy) {
                        auto response = hdr;
                        response.op = pf::net::SignalOp::connect_grant;
                        response.status = pf::net::SignalStatus::busy;
                        const auto busy_body = (cached.notify_busy && cached.offer_id != 0)
                            ? pf::net::encode_busy_offer(cached.offer_id)
                            : std::vector<uint8_t>{};
                        send_reply_with_keys(src, response, busy_body, pkt_keys, send);
                        return;
                    }
                    if (auto it_pending = pending_offers_.find(cached.offer.offer_id);
                        it_pending != pending_offers_.end()) {
                        pf::net::SignalHeader oh{};
                        oh.version = host.signal_keys.cred_id != 0 ? pf::net::kSignalProtocolVersionV3
                                                                   : pf::net::kSignalProtocolVersion;
                        oh.op = pf::net::SignalOp::session_offer;
                        oh.status = pf::net::SignalStatus::ok;
                        oh.request_id = hdr.request_id;
                        oh.timestamp_ms = now_ms;
                        send_reply_with_keys(host.srflx, oh, pf::net::encode_session_offer(cached.offer, host.host_token),
                                             host.signal_keys, send);
                    }
                    pf::net::SignalHeader gh = hdr;
                    gh.op = pf::net::SignalOp::connect_grant;
                    gh.status = pf::net::SignalStatus::ok;
                    send_reply_with_keys(src, gh, pf::net::encode_connect_grant(cached.grant), pkt_keys, send);
                    return;
                }
                for (const auto &[id, created] : cached.retired) {
                    (void)created;
                    if (id == hdr.request_id) {
                        return;
                    }
                }
                if (current) {
                    size_t live_ids = 0;
                    for (const auto &[id, created] : cached.retired) {
                        if (!live(created)) {
                            continue;
                        }
                        ++live_ids;
                    }
                    if (live_ids >= 512) {
                        ++stats_.rate_limit_drops;
                        return;
                    }
                }
            }

            // 计算本次会话的有效中继带宽上限（取控制端账号与被控端账号中更严格的限额）
            uint32_t session_max_kbps = authenticated_v3 ? cred_info.effective_max_kbps : 0;
            if (host.effective_max_kbps > 0) {
                session_max_kbps =
                    (session_max_kbps == 0) ? host.effective_max_kbps : std::min(session_max_kbps, host.effective_max_kbps);
            }

            RelayAllocation alloc{};
            bool alloc_ok = false;
            if (rated_alloc_relay_) {
                alloc_ok = rated_alloc_relay_(session_max_kbps, alloc);
            } else if (alloc_relay_) {
                alloc_ok = alloc_relay_(alloc);
            }
            if (!alloc_ok) {
                pf::net::SignalHeader rh = hdr;
                rh.op = pf::net::SignalOp::connect_grant;
                rh.status = pf::net::SignalStatus::internal_error;
                send_reply_with_keys(src, rh, {}, pkt_keys, send);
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
            pending.client_signal_keys = pkt_keys;
            pending.request_id = hdr.request_id;
            pending.notify_busy = req.notify_busy;
            pending.worker_index = alloc.worker_index;
            pending.slot_token24 = alloc.slot_token24;
            pending.created_ms = now_ms;
            pending_offers_[offer_id] = pending;

            if (active_grants_.size() >= kMaxActiveGrantRecords) {
                auto oldest = active_grants_.begin();
                for (auto git = active_grants_.begin(); git != active_grants_.end(); ++git) {
                    if (git->second.created_ms < oldest->second.created_ms) {
                        oldest = git;
                    }
                }
                if (oldest != active_grants_.end()) {
                    active_grants_.erase(oldest);
                }
            }
            ActiveGrantRecord grec{};
            grec.created_ms = now_ms;
            grec.snap.offer_id = offer_id;
            grec.snap.controller_user_id = authenticated_v3 ? cred_info.user_id : 0;
            grec.snap.controller_username = authenticated_v3 ? cred_info.username : "legacy_key";
            grec.snap.client_endpoint = pf::net::format_wire_endpoint(src);
            grec.snap.host_device_id = host.device_id;
            grec.snap.host_owner_user_id = host.owner_user_id;
            grec.snap.host_owner_username = host.owner_username;
            grec.snap.worker_index = alloc.worker_index;
            grec.snap.slot_token24 = alloc.slot_token24;
            grec.snap.max_kbps = session_max_kbps;
            grec.snap.force_relay = req.force_relay;
            grec.snap.created_epoch_sec = now_epoch_sec();
            active_grants_[offer_id] = std::move(grec);

            pf::net::SignalSessionOffer offer{};
            offer.offer_id = offer_id;
            offer.session_nonce = session_nonce;
            offer.relay_endpoint = relay_ep;
            offer.slot_token24 = alloc.slot_token24;
            offer.force_relay = req.force_relay;
            offer.host_bind_key = alloc.host_bind_key;
            offer.client_candidates = build_peer_candidate_list(src, req.client_lan_candidates);

            pf::net::SignalHeader oh{};
            oh.version =
                host.signal_keys.cred_id != 0 ? pf::net::kSignalProtocolVersionV3 : pf::net::kSignalProtocolVersion;
            oh.op = pf::net::SignalOp::session_offer;
            oh.status = pf::net::SignalStatus::ok;
            oh.request_id = hdr.request_id;
            oh.timestamp_ms = now_ms;
            send_reply_with_keys(host.srflx, oh, pf::net::encode_session_offer(offer, host.host_token),
                                 host.signal_keys, send);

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
            send_reply_with_keys(src, gh, pf::net::encode_connect_grant(grant), pkt_keys, send);
            if (dit != recent_connect_grants_.end() || recent_connect_grants_.size() < 4096) {
                CachedConnectGrant cached{};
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
                    active_grants_.erase(ack.offer_id);
                    if (release_relay_) {
                        release_relay_(pending.worker_index, pending.slot_token24);
                    }
                    if (pending.notify_busy) {
                        const uint8_t ver = pending.client_signal_keys.cred_id != 0 ? pf::net::kSignalProtocolVersionV3
                                                                                    : pf::net::kSignalProtocolVersion;
                        const pf::net::SignalHeader busy{ver, pf::net::SignalOp::connect_grant,
                                                         pf::net::SignalStatus::busy, pending.request_id, now_ms};
                        send_reply_with_keys(pending.client, busy, pf::net::encode_busy_offer(pending.offer_id),
                                             pending.client_signal_keys, send);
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

    if (store_ptr != nullptr) {
        for (const auto &n : notices) {
            store_ptr->notify_host_online_state(n.device_id, n.online, n.busy, n.ip);
        }
    }
}

void SignalingService::tick(uint64_t now_ms)
{
    AuthStore *store_ptr = nullptr;
    std::vector<std::string> expired_host_ids;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (now_ms - last_cleanup_ms_ < 5000) {
            return;
        }
        last_cleanup_ms_ = now_ms;
        store_ptr = auth_store_;

        for (auto it = online_hosts_.begin(); it != online_hosts_.end();) {
            if (now_ms > it->second.last_seen_ms && now_ms - it->second.last_seen_ms > kHostOfflineTimeoutMs) {
                expired_host_ids.push_back(it->first);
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
        for (auto it = active_grants_.begin(); it != active_grants_.end();) {
            if (now_ms > it->second.created_ms && now_ms - it->second.created_ms > kActiveGrantTrackTtlMs) {
                it = active_grants_.erase(it);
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
        prune_expired_nonces_locked(now_ms);

        if (now_ms >= last_registry_sweep_ms_ && (now_ms - last_registry_sweep_ms_) >= kRegistrySweepIntervalMs) {
            last_registry_sweep_ms_ = now_ms;
            if (evict_inactive_devices_locked(now_epoch_sec())) {
                save_registry_locked();
                stats_.hosts_registered_total = registry_.size();
            }
        }
    }

    if (store_ptr != nullptr) {
        for (const auto &dev_id : expired_host_ids) {
            store_ptr->notify_host_online_state(dev_id, false, false, "");
        }
    }
}

SignalingStats SignalingService::stats() const
{
    std::lock_guard<std::mutex> lock(mu_);
    SignalingStats s = stats_;
    s.hosts_online = online_hosts_.size();
    return s;
}

std::vector<OnlineHostSnapshot> SignalingService::snapshot_online_hosts() const
{
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OnlineHostSnapshot> out;
    out.reserve(online_hosts_.size());
    for (const auto &kv : online_hosts_) {
        OnlineHostSnapshot s{};
        s.device_id = kv.second.device_id;
        s.owner_user_id = kv.second.owner_user_id;
        s.owner_username = kv.second.owner_username;
        s.srflx_endpoint = pf::net::format_wire_endpoint(kv.second.srflx);
        s.connected_epoch_sec = kv.second.connected_epoch_sec;
        s.last_seen_epoch_sec = kv.second.last_seen_epoch_sec;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<ActiveRelayGrantSnapshot> SignalingService::snapshot_active_grants() const
{
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ActiveRelayGrantSnapshot> out;
    out.reserve(active_grants_.size());
    for (const auto &kv : active_grants_) {
        out.push_back(kv.second.snap);
    }
    std::sort(out.begin(), out.end(), [](const ActiveRelayGrantSnapshot &a, const ActiveRelayGrantSnapshot &b) {
        return a.offer_id > b.offer_id;
    });
    return out;
}

bool SignalingService::is_device_id_registered_to_other_pubkey(
    std::string_view device_id,
    const std::array<uint8_t, pf::net::kP256UncompressedPubKeySize> &pubkey_p256) const
{
    std::lock_guard<std::mutex> lock(mu_);
    auto it = registry_.find(std::string(device_id));
    if (it == registry_.end()) {
        return false;
    }
    return it->second.pubkey_p256 != pubkey_p256;
}

void SignalingService::revoke_user_or_device(uint64_t user_id, const std::string &device_id_or_empty)
{
    AuthStore *store_ptr = nullptr;
    std::vector<std::string> offline_ids;
    std::vector<std::pair<uint32_t, uint32_t>> slots_to_release;
    {
        std::lock_guard<std::mutex> lock(mu_);
        store_ptr = auth_store_;
        for (auto it = online_hosts_.begin(); it != online_hosts_.end();) {
            const bool match = (!device_id_or_empty.empty() && it->first == device_id_or_empty)
                || (device_id_or_empty.empty() && user_id != 0 && it->second.owner_user_id == user_id);
            if (match) {
                offline_ids.push_back(it->first);
                it = online_hosts_.erase(it);
            } else {
                ++it;
            }
        }

        for (auto it = active_grants_.begin(); it != active_grants_.end();) {
            const ActiveRelayGrantSnapshot &g = it->second.snap;
            const bool match = (!device_id_or_empty.empty() && g.host_device_id == device_id_or_empty)
                || (device_id_or_empty.empty() && user_id != 0
                    && (g.controller_user_id == user_id || g.host_owner_user_id == user_id));
            if (match) {
                slots_to_release.emplace_back(g.worker_index, g.slot_token24);
                pending_offers_.erase(g.offer_id);
                it = active_grants_.erase(it);
            } else {
                ++it;
            }
        }
        recent_connect_grants_.clear();
    }

    if (release_relay_) {
        for (const auto &[w, tok] : slots_to_release) {
            release_relay_(w, tok);
        }
    }
    if (store_ptr != nullptr) {
        for (const auto &dev_id : offline_ids) {
            store_ptr->notify_host_online_state(dev_id, false, false, "");
        }
    }
}

bool SignalingService::kick_relay_grant(uint64_t offer_id)
{
    uint32_t worker_idx = 0;
    uint32_t slot_tok = 0;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto git = active_grants_.find(offer_id);
        if (git != active_grants_.end()) {
            worker_idx = git->second.snap.worker_index;
            slot_tok = git->second.snap.slot_token24;
            active_grants_.erase(git);
            pending_offers_.erase(offer_id);
            recent_connect_grants_.clear();
            found = true;
        }
    }
    if (found && release_relay_) {
        release_relay_(worker_idx, slot_tok);
    }
    return found;
}

} // namespace pf::srv
