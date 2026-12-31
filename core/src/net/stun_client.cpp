#include "stun_client.h"

#include "../log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace pf::net {

namespace {

constexpr uint16_t kStunBindingRequest = 0x0001u;
constexpr uint16_t kStunBindingSuccessResponse = 0x0101u;
constexpr uint16_t kStunAttrMappedAddress = 0x0001u;
constexpr uint16_t kStunAttrXorMappedAddress = 0x0020u;

constexpr size_t kMaxStunCandidates = 4;
constexpr size_t kMaxEndpointsPerStunHost = 4;
constexpr size_t kMaxTotalStunProbes = 14;
constexpr int64_t kClientProbeRetryUs = 80000;        // 80 ms 无回包则补发一次 STUN 请求
constexpr int64_t kClientPostFirstReplyGraceUs = 60000; // 首包到达后再等 60 ms，确保双 WAN / ECMP 不同出口的 STUN 回包收齐
constexpr int64_t kHostProbeRetryUs = 1000000;        // 被控端首次探测失败时 1 秒重试一次
constexpr int64_t kHostRefreshIntervalUs = 25000000;  // 被控端每 25 秒刷新一次 STUN 反射地址并保活 NAT 映射
constexpr int64_t kDnsCacheTtlSec = 300;

struct StunTargetSpec {
    std::string host;
    uint16_t port = 3478;
    std::string label;
};

struct ResolvedStunTarget {
    Endpoint ep{};
    std::string label;
};

void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

uint16_t get_be16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t get_be32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

std::string trim_copy(std::string_view sv)
{
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::string to_lower_copy(std::string s)
{
    for (char &c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string read_env_stun_servers(bool &is_set)
{
    is_set = false;
    std::string val;
#if defined(_WIN32)
    char *buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, "PF_STUN_SERVERS") == 0 && buf != nullptr) {
        is_set = true;
        val.assign(buf);
        std::free(buf);
    }
#else
    if (const char *env = std::getenv("PF_STUN_SERVERS"); env != nullptr) {
        is_set = true;
        val.assign(env);
    }
#endif
    return trim_copy(val);
}

std::vector<StunTargetSpec> default_stun_specs()
{
    // 国内多运营商/多 ASN 节点优先（并发覆盖双 WAN / ECMP 不同出口路由），海外通用节点作兜底。
    return {
        {"stun.douyucdn.cn", 18000, "stun.douyucdn.cn:18000"},
        {"stun.hitv.com", 3478, "stun.hitv.com:3478"},
        {"stun.chat.bilibili.com", 3478, "stun.chat.bilibili.com:3478"},
        {"stun.nextcloud.com", 3478, "stun.nextcloud.com:3478"},
        {"stun.l.google.com", 19302, "stun.l.google.com:19302"},
    };
}

std::vector<StunTargetSpec> parse_stun_specs(std::string_view csv)
{
    std::vector<StunTargetSpec> out;
    size_t start = 0;
    while (start < csv.size() && out.size() < 8) {
        size_t comma = csv.find(',', start);
        if (comma == std::string_view::npos) {
            comma = csv.size();
        }
        std::string item = trim_copy(csv.substr(start, comma - start));
        start = comma + 1;
        if (item.empty()) {
            continue;
        }
        std::string host = item;
        uint16_t port = 3478;
        if (const size_t colon = item.rfind(':'); colon != std::string::npos) {
            host = trim_copy(std::string_view(item).substr(0, colon));
            const std::string port_s = trim_copy(std::string_view(item).substr(colon + 1));
            char *end = nullptr;
            const unsigned long pv = std::strtoul(port_s.c_str(), &end, 10);
            if (port_s.empty() || end == port_s.c_str() || *end != '\0' || pv == 0 || pv > 65535u) {
                continue;
            }
            port = static_cast<uint16_t>(pv);
        }
        if (host.empty()) {
            continue;
        }
        out.push_back({host, port, host + ":" + std::to_string(port)});
    }
    return out;
}

// 从单个域名的多条 A 记录中挑选子网与哈希分布最分散的若干地址，确保多 WAN / ECMP 路由器能探测到全部公网出口。
std::vector<Endpoint> select_diverse_endpoints(const std::vector<Endpoint> &all, size_t max_count)
{
    std::vector<Endpoint> picked;
    if (all.empty() || max_count == 0) {
        return picked;
    }
    picked.reserve(std::min(all.size(), max_count));
    auto contains_ep = [&](const Endpoint &ep) {
        for (const Endpoint &e : picked) {
            if (e == ep) {
                return true;
            }
        }
        return false;
    };
    auto contains_prefix = [&](uint32_t mask) {
        return [&, mask](const Endpoint &ep) {
            const uint32_t pfx = endpoint_to_wire(ep).addr_be & mask;
            for (const Endpoint &e : picked) {
                if ((endpoint_to_wire(e).addr_be & mask) == pfx) {
                    return true;
                }
            }
            return false;
        };
    };

    // Pass 1: 不同 /16 子网优先
    auto has_slash16 = contains_prefix(0xFFFF0000u);
    for (const Endpoint &ep : all) {
        if (picked.size() >= max_count) {
            return picked;
        }
        if (!has_slash16(ep)) {
            picked.push_back(ep);
        }
    }
    // Pass 2: 不同 /24 子网优先
    auto has_slash24 = contains_prefix(0xFFFFFF00u);
    for (const Endpoint &ep : all) {
        if (picked.size() >= max_count) {
            return picked;
        }
        if (!contains_ep(ep) && !has_slash24(ep)) {
            picked.push_back(ep);
        }
    }
    // Pass 3: 同一 /24 内首、尾、中分散采样以命中不同 ECMP 哈希桶
    const size_t spread_indices[] = {all.size() - 1, all.size() / 2};
    for (size_t idx : spread_indices) {
        if (picked.size() >= max_count) {
            return picked;
        }
        if (!contains_ep(all[idx])) {
            picked.push_back(all[idx]);
        }
    }
    for (const Endpoint &ep : all) {
        if (picked.size() >= max_count) {
            break;
        }
        if (!contains_ep(ep)) {
            picked.push_back(ep);
        }
    }
    return picked;
}

// 进程级并行增量异步 DNS 解析缓存：字面 IPv4 零延迟同步解析，多个域名独立并行解析并增量发布，
// 避免单个慢域名拖慢首轮 STUN 探测；使用 shared_ptr 持有状态，进程退出时后台线程亦无析构竞态。
class StunDnsCache {
public:
    static StunDnsCache &instance()
    {
        static StunDnsCache cache;
        return cache;
    }

    std::vector<ResolvedStunTarget> query_and_trigger(const std::string &cache_key,
                                                      const std::vector<StunTargetSpec> &specs,
                                                      bool &out_dns_pending)
    {
        out_dns_pending = false;
        std::vector<ResolvedStunTarget> immediate;
        std::vector<StunTargetSpec> need_dns;
        for (const StunTargetSpec &spec : specs) {
            WireEndpoint literal{};
            if (parse_wire_ipv4_literal(spec.label, spec.port, literal)) {
                immediate.push_back({wire_to_endpoint(literal), spec.label});
            } else {
                need_dns.push_back(spec);
            }
        }
        if (need_dns.empty()) {
            return immediate;
        }

        const auto now = std::chrono::steady_clock::now();
        bool spawn_workers = false;
        uint64_t gen = 0;
        {
            const std::lock_guard<std::mutex> lock(state_->mutex);
            Entry &entry = state_->entries[cache_key];
            for (const ResolvedStunTarget &r : entry.resolved) {
                immediate.push_back(r);
            }
            const bool expired = !entry.has_resolved_once
                || std::chrono::duration_cast<std::chrono::seconds>(now - entry.updated_at).count() >= kDnsCacheTtlSec;
            if (!entry.in_flight && expired) {
                entry.in_flight = true;
                entry.pending_workers = need_dns.size();
                entry.wrote_in_gen = false;
                gen = ++entry.generation;
                spawn_workers = true;
            }
            out_dns_pending = entry.in_flight || !entry.has_resolved_once;
        }

        if (spawn_workers) {
            std::shared_ptr<CacheState> state = state_;
            for (const StunTargetSpec &spec : need_dns) {
                std::thread([state, cache_key, spec, gen]() {
                    std::vector<Endpoint> all_eps;
                    std::string err;
                    std::vector<Endpoint> picked;
                    if (resolve_all(spec.host, spec.port, all_eps, err)) {
                        picked = select_diverse_endpoints(all_eps, kMaxEndpointsPerStunHost);
                    }

                    const std::lock_guard<std::mutex> lock(state->mutex);
                    Entry &entry = state->entries[cache_key];
                    if (entry.generation != gen) {
                        return;
                    }
                    if (!picked.empty()) {
                        if (!entry.wrote_in_gen) {
                            entry.resolved.clear();
                            entry.wrote_in_gen = true;
                        }
                        for (const Endpoint &ep : picked) {
                            if (entry.resolved.size() >= kMaxTotalStunProbes) {
                                break;
                            }
                            bool dup = false;
                            for (const ResolvedStunTarget &existing : entry.resolved) {
                                if (existing.ep == ep) {
                                    dup = true;
                                    break;
                                }
                            }
                            if (!dup) {
                                const std::string label = (all_eps.size() > 1)
                                    ? (spec.host + "(" + to_string(ep) + ")")
                                    : spec.label;
                                entry.resolved.push_back({ep, label});
                            }
                        }
                    }
                    if (entry.pending_workers > 0) {
                        --entry.pending_workers;
                    }
                    if (entry.pending_workers == 0) {
                        entry.has_resolved_once = true;
                        entry.updated_at = std::chrono::steady_clock::now();
                        entry.in_flight = false;
                    }
                }).detach();
            }
        }
        return immediate;
    }

private:
    struct Entry {
        std::vector<ResolvedStunTarget> resolved;
        uint64_t generation = 0;
        size_t pending_workers = 0;
        bool wrote_in_gen = false;
        bool has_resolved_once = false;
        bool in_flight = false;
        std::chrono::steady_clock::time_point updated_at{};
    };

    struct CacheState {
        std::mutex mutex;
        std::unordered_map<std::string, Entry> entries;
    };

    std::shared_ptr<CacheState> state_ = std::make_shared<CacheState>();
};

} // namespace

void build_stun_binding_request(const std::array<uint8_t, 12> &tx_id, uint8_t out[kStunHeaderSize])
{
    put_be16(out + 0, kStunBindingRequest);
    put_be16(out + 2, 0);
    put_be32(out + 4, kStunMagicCookie);
    std::memcpy(out + 8, tx_id.data(), tx_id.size());
}

bool parse_stun_binding_response(const uint8_t *data, size_t size, const std::array<uint8_t, 12> &expected_tx_id,
                                 WireEndpoint &out_mapped)
{
    if (data == nullptr || size < kStunHeaderSize) {
        return false;
    }
    const uint16_t msg_type = get_be16(data + 0);
    const uint16_t msg_len = get_be16(data + 2);
    const uint32_t cookie = get_be32(data + 4);
    if (msg_type != kStunBindingSuccessResponse || cookie != kStunMagicCookie || (msg_len & 3u) != 0
        || size < kStunHeaderSize + static_cast<size_t>(msg_len)) {
        return false;
    }
    if (std::memcmp(data + 8, expected_tx_id.data(), expected_tx_id.size()) != 0) {
        return false;
    }

    bool have_xor = false;
    bool have_raw = false;
    WireEndpoint xor_ep{};
    WireEndpoint raw_ep{};

    size_t offset = kStunHeaderSize;
    const size_t end = kStunHeaderSize + static_cast<size_t>(msg_len);
    while (offset + 4 <= end) {
        const uint16_t attr_type = get_be16(data + offset);
        const uint16_t attr_len = get_be16(data + offset + 2);
        offset += 4;
        if (offset + attr_len > end) {
            return false;
        }
        if (attr_type == kStunAttrXorMappedAddress && attr_len >= 8 && data[offset + 1] == 0x01u) {
            xor_ep.port_be = static_cast<uint16_t>(get_be16(data + offset + 2) ^ static_cast<uint16_t>(kStunMagicCookie >> 16));
            xor_ep.addr_be = get_be32(data + offset + 4) ^ kStunMagicCookie;
            if (xor_ep.valid()) {
                have_xor = true;
                break;
            }
        } else if (attr_type == kStunAttrMappedAddress && attr_len >= 8 && data[offset + 1] == 0x01u) {
            raw_ep.port_be = get_be16(data + offset + 2);
            raw_ep.addr_be = get_be32(data + offset + 4);
            if (raw_ep.valid()) {
                have_raw = true;
            }
        }
        const size_t padded = (static_cast<size_t>(attr_len) + 3u) & ~static_cast<size_t>(3u);
        if (offset + padded > end) {
            break;
        }
        offset += padded;
    }

    if (have_xor) {
        out_mapped = xor_ep;
        return true;
    }
    if (have_raw) {
        out_mapped = raw_ep;
        return true;
    }
    return false;
}

// ---- StunGatherer ----

void StunGatherer::init(Mode mode, bool server_is_loopback)
{
    mode_ = mode;
    probes_.clear();
    discovered_.clear();
    symmetric_nat_ = false;
    round_start_us_ = 0;
    first_reply_us_ = 0;
    next_refresh_us_ = 0;
    enabled_ = false;
    dns_pending_ = false;
    use_custom_servers_ = false;
    custom_spec_.clear();

    bool env_set = false;
    const std::string env_val = read_env_stun_servers(env_set);
    if (env_set) {
        const std::string lower = to_lower_copy(env_val);
        if (lower.empty() || lower == "0" || lower == "off" || lower == "none" || lower == "false") {
            return;
        }
        use_custom_servers_ = true;
        custom_spec_ = env_val;
        enabled_ = !parse_stun_specs(custom_spec_).empty();
    } else if (!server_is_loopback) {
        enabled_ = true;
    }

    if (enabled_) {
        sync_resolved_servers();
    }
}

void StunGatherer::sync_resolved_servers()
{
    if (!enabled_) {
        return;
    }
    const std::vector<StunTargetSpec> specs = use_custom_servers_ ? parse_stun_specs(custom_spec_) : default_stun_specs();
    const std::string cache_key = use_custom_servers_ ? ("custom:" + custom_spec_) : "default";
    const std::vector<ResolvedStunTarget> targets =
        StunDnsCache::instance().query_and_trigger(cache_key, specs, dns_pending_);
    for (const ResolvedStunTarget &t : targets) {
        if (probes_.size() >= kMaxTotalStunProbes) {
            break;
        }
        bool exists = false;
        for (const PendingProbe &p : probes_) {
            if (p.server_ep == t.ep) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            PendingProbe p{};
            p.server_ep = t.ep;
            p.label = t.label;
            p.is_loopback_server = t.ep.is_loopback();
            probes_.push_back(std::move(p));
        }
    }
}

void StunGatherer::send_probe(PendingProbe &probe, int64_t now_us, UdpSocket &socket)
{
    if (!random_bytes_csprng(probe.tx_id.data(), probe.tx_id.size())) {
        return;
    }
    uint8_t req[kStunHeaderSize];
    build_stun_binding_request(probe.tx_id, req);
    if (socket.send_to(probe.server_ep, req, sizeof(req))) {
        probe.last_sent_us = now_us;
        ++probe.attempts;
    }
}

void StunGatherer::start_round(int64_t now_us, UdpSocket &socket)
{
    if (!enabled_) {
        return;
    }
    sync_resolved_servers();
    round_start_us_ = now_us;
    first_reply_us_ = 0;
    next_refresh_us_ = (mode_ == Mode::host) ? (now_us + kHostRefreshIntervalUs) : 0;
    for (PendingProbe &p : probes_) {
        p.attempts = 0;
        p.responded = false;
        p.last_sent_us = 0;
        p.mapped = {};
        send_probe(p, now_us, socket);
    }
}

bool StunGatherer::client_ready_to_dial(int64_t now_us) const
{
    if (!enabled_) {
        return true;
    }
    if (discovered_.empty() || first_reply_us_ == 0) {
        return false;
    }
    bool all_responded = !dns_pending_ && !probes_.empty();
    for (const PendingProbe &p : probes_) {
        if (!p.responded) {
            all_responded = false;
            break;
        }
    }
    if (all_responded) {
        return true;
    }
    return (now_us - first_reply_us_) >= kClientPostFirstReplyGraceUs;
}

void StunGatherer::tick(int64_t now_us, UdpSocket &socket)
{
    if (!enabled_) {
        return;
    }
    sync_resolved_servers();
    if (round_start_us_ == 0) {
        start_round(now_us, socket);
        return;
    }
    if (mode_ == Mode::host && next_refresh_us_ > 0 && now_us >= next_refresh_us_) {
        start_round(now_us, socket);
        return;
    }

    const int64_t retry_us = (mode_ == Mode::client) ? kClientProbeRetryUs : kHostProbeRetryUs;
    const uint8_t max_attempts = (mode_ == Mode::client) ? 2u : 3u;
    for (PendingProbe &p : probes_) {
        if (p.responded || p.attempts >= max_attempts) {
            continue;
        }
        if (p.attempts == 0 || (now_us - p.last_sent_us) >= retry_us) {
            send_probe(p, now_us, socket);
        }
    }
}

bool StunGatherer::record_mapped_endpoint(const PendingProbe &probe, const WireEndpoint &mapped)
{
    if (!mapped.valid()) {
        return false;
    }
    // 生产公网 STUN 仅接受公网 IPv4（防止异常网关/假 STUN 污染）；本地回环 STUN 测试允许任意合法地址。
    if (!probe.is_loopback_server && !is_public_ipv4(mapped.addr_be)) {
        return false;
    }

    for (WireEndpoint &existing : discovered_) {
        if (existing == mapped) {
            return false;
        }
        if (existing.addr_be == mapped.addr_be && existing.port_be != mapped.port_be) {
            // 同一公网 IP 映射到不同端口：刷新周期内可能是 NAT 端口漂移，或本轮多 STUN 揭示了对称型 NAT。
            bool same_round_conflict = false;
            for (const PendingProbe &other : probes_) {
                if (&other != &probe && other.responded && other.mapped.addr_be == mapped.addr_be
                    && other.mapped.port_be != mapped.port_be) {
                    same_round_conflict = true;
                    break;
                }
            }
            if (same_round_conflict && !symmetric_nat_) {
                symmetric_nat_ = true;
                log(PF_LOG_INFO, "stun: symmetric NAT detected (%s vs %s via %s)",
                    format_wire_endpoint(existing).c_str(), format_wire_endpoint(mapped).c_str(), probe.label.c_str());
            }
            existing = mapped;
            return true;
        }
    }

    if (discovered_.size() < kMaxStunCandidates) {
        discovered_.push_back(mapped);
        return true;
    }
    return false;
}

bool StunGatherer::on_datagram(const Endpoint &from, const uint8_t *data, size_t size, int64_t now_us,
                               bool &out_changed)
{
    out_changed = false;
    if (!enabled_ || data == nullptr || size < kStunHeaderSize || !is_stun_packet_byte(data[0])) {
        return false;
    }

    for (PendingProbe &p : probes_) {
        if (p.attempts == 0 || p.server_ep != from) {
            continue;
        }
        WireEndpoint mapped{};
        if (!parse_stun_binding_response(data, size, p.tx_id, mapped)) {
            continue;
        }
        p.responded = true;
        p.mapped = mapped;
        if (first_reply_us_ == 0) {
            first_reply_us_ = now_us;
        }
        out_changed = record_mapped_endpoint(p, mapped);
        if (out_changed) {
            log(PF_LOG_INFO, "stun: discovered reflexive candidate %s via %s",
                format_wire_endpoint(mapped).c_str(), p.label.c_str());
        }
        return true;
    }
    return false;
}

} // namespace pf::net
