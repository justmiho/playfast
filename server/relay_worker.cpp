#include "relay_worker.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace pf::srv {

uint64_t server_now_ns()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

// ---- RelaySlotTable ----

RelaySlotTable::RelaySlotTable(uint32_t max_slots, uint32_t idle_timeout_sec)
    : slots_(std::clamp<uint32_t>(max_slots, 64u, pf::net::kMaxSlotIndex + 1u)),
      idle_timeout_ns_(static_cast<uint64_t>(std::max<uint32_t>(idle_timeout_sec, 5u)) * 1'000'000'000ull)
{
}

void RelaySlotTable::apply_command(const SlotCommand &cmd, uint64_t now_ns)
{
    if (cmd.slot_index >= slots_.size()) {
        return;
    }
    RelaySlot &slot = slots_[cmd.slot_index];
    if (cmd.type == SlotCmdType::release) {
        if (slot.active && (cmd.gen6 == 0 || slot.gen6 == cmd.gen6)) {
            slot.active = false;
            slot.gen6 = 0;
            slot.side[0].bound = false;
            slot.side[1].bound = false;
            if (stats_.slots_active > 0) {
                --stats_.slots_active;
            }
        }
        return;
    }

    const bool was_active = slot.active;
    slot = {};
    slot.active = true;
    slot.gen6 = (cmd.gen6 == 0 || cmd.gen6 > pf::net::kMaxSlotGeneration) ? 1u : cmd.gen6;
    slot.max_kbps = cmd.max_session_kbps;
    slot.last_activity_ns = now_ns;
    slot.last_refill_ns = now_ns;
    if (slot.max_kbps > 0) {
        // 允许 150 ms 突发（足以完整容纳 1080p/2.5K 关键帧突增而不触发误丢）。
        const uint64_t bytes_per_sec = static_cast<uint64_t>(slot.max_kbps) * 125ull;
        slot.max_burst_bytes = std::max<uint64_t>((bytes_per_sec * 150ull) / 1000ull, 65536ull);
        slot.byte_tokens = slot.max_burst_bytes;
    }
    slot.side[0].bind_key = cmd.client_bind_key;
    slot.side[1].bind_key = cmd.host_bind_key;
    if (!was_active) {
        ++stats_.slots_active;
    }
}

RelayAction RelaySlotTable::process_datagram(const pf::net::WireEndpoint &src, const uint8_t *data, size_t size,
                                             uint64_t now_ns, pf::net::WireEndpoint &out_dst,
                                             uint8_t out_reply[pf::net::kRelayBindAckSize], size_t &out_reply_len)
{
    out_reply_len = 0;
    if (data == nullptr || size == 0) {
        return RelayAction::drop;
    }

    const uint8_t first = data[0];
    // 热路径：4 字节裸 UDP 中继数据包（0x08 C2H / 0x09 H2C），O(1) 数组查表 + 1 条 64 位源地址比对，0 加密。
    if (pf::net::is_relay_data_byte(first)) {
        uint8_t dir_byte = 0;
        uint32_t token24 = 0;
        if (!pf::net::read_relay_header(data, size, dir_byte, token24)) {
            ++stats_.packets_dropped_unauth;
            return RelayAction::drop;
        }
        const uint32_t idx = pf::net::slot_token_index(token24);
        const uint8_t gen = pf::net::slot_token_gen(token24);
        if (idx >= slots_.size()) {
            ++stats_.packets_dropped_unauth;
            return RelayAction::drop;
        }
        RelaySlot &slot = slots_[idx];
        const size_t dir = static_cast<size_t>(dir_byte & 1u); // 0 = Client->Host, 1 = Host->Client
        if (!slot.active || slot.gen6 != gen || !slot.side[dir].bound
            || slot.side[dir].endpoint.key() != src.key()) {
            ++stats_.packets_dropped_unauth;
            return RelayAction::drop;
        }
        const SideState &peer = slot.side[dir ^ 1u];
        if (!peer.bound) {
            // 对端尚未完成 RelayBind，丢弃但不计为攻击包。
            return RelayAction::drop;
        }

        // 令牌桶单会话限速（0 表示不限速）。
        if (slot.max_kbps > 0) {
            if (now_ns > slot.last_refill_ns) {
                const uint64_t dt_ns = now_ns - slot.last_refill_ns;
                // bytes/sec = kbps * 125; added = dt_ns * kbps * 125 / 1e9 = dt_ns * kbps / 8,000,000
                const uint64_t added = (dt_ns * static_cast<uint64_t>(slot.max_kbps)) / 8'000'000ull;
                if (added > 0) {
                    slot.byte_tokens = std::min(slot.max_burst_bytes, slot.byte_tokens + added);
                    slot.last_refill_ns = now_ns;
                }
            }
            if (slot.byte_tokens < size) {
                ++stats_.packets_dropped_ratelimit;
                return RelayAction::drop;
            }
            slot.byte_tokens -= size;
        }

        slot.last_activity_ns = now_ns;
        ++stats_.packets_forwarded;
        stats_.bytes_forwarded += size;
        out_dst = peer.endpoint;
        return RelayAction::forward_inplace;
    }

    // 鉴权绑定包（0x0A RelayBind）：首次建连及 NAT 端口漂移时更新端点。
    if (first == pf::net::kWireRelayBind) {
        pf::net::RelayRole role{};
        uint32_t token24 = 0;
        if (!pf::net::peek_relay_bind_slot(data, size, role, token24)) {
            ++stats_.bind_requests_rejected;
            return RelayAction::drop;
        }
        const uint32_t idx = pf::net::slot_token_index(token24);
        const uint8_t gen = pf::net::slot_token_gen(token24);
        if (idx >= slots_.size()) {
            ++stats_.bind_requests_rejected;
            return RelayAction::drop;
        }
        RelaySlot &slot = slots_[idx];
        if (!slot.active || slot.gen6 != gen) {
            // 无效或过期槽位：静默丢弃以防盲扫探测槽位状态。
            ++stats_.bind_requests_rejected;
            return RelayAction::drop;
        }
        const size_t side_idx = (role == pf::net::RelayRole::client) ? 0u : 1u;
        pf::net::RelayBindMsg msg{};
        if (!pf::net::parse_and_verify_relay_bind(data, size, slot.side[side_idx].bind_key, msg)) {
            ++stats_.bind_requests_rejected;
            return RelayAction::drop;
        }
        SideState &side = slot.side[side_idx];
        if (side.bound && static_cast<int16_t>(msg.bind_seq - side.last_bind_seq) < 0) {
            ++stats_.bind_requests_rejected;
            return RelayAction::drop;
        }
        side.endpoint = src;
        side.last_bind_seq = msg.bind_seq;
        side.bound = true;
        slot.last_activity_ns = now_ns;
        ++stats_.bind_requests_ok;

        pf::net::RelayBindAckMsg ack{};
        ack.status = pf::net::RelayBindStatus::ok;
        ack.bind_seq = msg.bind_seq;
        ack.slot_token24 = token24;
        ack.peer_bound = slot.side[side_idx ^ 1u].bound;
        ack.max_relay_kbps = slot.max_kbps;
        pf::net::write_relay_bind_ack(ack, out_reply);
        out_reply_len = pf::net::kRelayBindAckSize;
        out_dst = src;
        return RelayAction::reply_small;
    }

    // 其余未知首字节一律 0 字节静默黑洞丢弃。
    ++stats_.packets_dropped_unauth;
    return RelayAction::drop;
}

void RelaySlotTable::sweep_expired(uint64_t now_ns, uint32_t stride)
{
    if (slots_.empty()) {
        return;
    }
    const uint32_t count = std::min<uint32_t>(stride, static_cast<uint32_t>(slots_.size()));
    for (uint32_t i = 0; i < count; ++i) {
        RelaySlot &slot = slots_[sweep_cursor_];
        if (++sweep_cursor_ >= slots_.size()) {
            sweep_cursor_ = 0;
        }
        if (slot.active && now_ns > slot.last_activity_ns && (now_ns - slot.last_activity_ns) >= idle_timeout_ns_) {
            slot.active = false;
            slot.gen6 = 0;
            slot.side[0].bound = false;
            slot.side[1].bound = false;
            if (stats_.slots_active > 0) {
                --stats_.slots_active;
            }
            ++stats_.slots_expired;
        }
    }
}

// ---- RelayWorker 公共方法 ----

RelayWorker::RelayWorker() = default;

RelayWorker::~RelayWorker()
{
    stop();
}

RelayWorkerStats RelayWorker::snapshot_stats() const
{
    RelayWorkerStats s{};
    s.packets_forwarded = stat_pkts_fwd_.load(std::memory_order_relaxed);
    s.bytes_forwarded = stat_bytes_fwd_.load(std::memory_order_relaxed);
    s.packets_dropped_unauth = stat_drop_unauth_.load(std::memory_order_relaxed);
    s.packets_dropped_ratelimit = stat_drop_rate_.load(std::memory_order_relaxed);
    s.bind_requests_ok = stat_bind_ok_.load(std::memory_order_relaxed);
    s.bind_requests_rejected = stat_bind_rej_.load(std::memory_order_relaxed);
    s.signal_packets_routed = stat_sig_routed_.load(std::memory_order_relaxed);
    s.slots_active = stat_slots_active_.load(std::memory_order_relaxed);
    return s;
}

} // namespace pf::srv
