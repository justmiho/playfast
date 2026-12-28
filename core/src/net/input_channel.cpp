#include "input_channel.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pf::net {

namespace {

constexpr uint8_t kMediaMarker = 0x80;
constexpr int64_t kDefaultRetransmitIntervalUs = 25000;
constexpr int64_t kMinRetransmitIntervalUs = 15000;
constexpr int64_t kMaxRetransmitIntervalUs = 100000;

void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

uint16_t get_u16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t get_u32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint32_t float_to_bits(float v)
{
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v), "float must be 32-bit IEEE-754");
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

float bits_to_float(uint32_t bits)
{
    float v = 0.0f;
    static_assert(sizeof(bits) == sizeof(v), "float must be 32-bit IEEE-754");
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

int32_t seq_diff(uint32_t a, uint32_t b)
{
    return static_cast<int32_t>(a - b);
}

pf_input_event normalize_event(const pf_input_event &in)
{
    pf_input_event out{};
    out.type = in.type;
    out.sequence = in.sequence;
    switch (in.type) {
    case PF_INPUT_POINTER_MOTION:
    case PF_INPUT_POINTER_RELATIVE:
    case PF_INPUT_POINTER_WHEEL:
        out.x = in.x;
        out.y = in.y;
        break;
    case PF_INPUT_POINTER_BUTTON:
        out.code = in.code;
        out.pressed = in.pressed != 0 ? 1u : 0u;
        break;
    case PF_INPUT_KEY:
        out.code = in.code;
        out.pressed = in.pressed != 0 ? 1u : 0u;
        out.flags = in.flags & PF_KEY_FLAG_REPEAT;
        break;
    }
    return out;
}

} // namespace

bool is_valid_input_event(const pf_input_event &event)
{
    switch (event.type) {
    case PF_INPUT_POINTER_MOTION:
    case PF_INPUT_POINTER_RELATIVE:
    case PF_INPUT_POINTER_WHEEL:
        return std::isfinite(event.x) && std::isfinite(event.y);
    case PF_INPUT_POINTER_BUTTON:
        return event.code >= static_cast<uint32_t>(PF_MOUSE_BUTTON_LEFT)
            && event.code <= static_cast<uint32_t>(PF_MOUSE_BUTTON_X2);
    case PF_INPUT_KEY:
        return event.code >= 1u && event.code <= 0xFFFFu;
    }
    return false;
}

size_t write_input_packet(const InputPacket &packet, uint8_t *out)
{
    if (out == nullptr || packet.events.empty() || packet.events.size() > kMaxInputEventsPerPacket) {
        return 0;
    }
    for (size_t i = 0; i < packet.events.size(); ++i) {
        if (!is_valid_input_event(packet.events[i])) {
            return 0;
        }
        if (i > 0 && seq_diff(packet.events[i].sequence, packet.events[i - 1].sequence) <= 0) {
            return 0;
        }
    }

    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::input);
    out[1] = static_cast<uint8_t>(packet.events.size());
    out[2] = 0;
    out[3] = 0;
    put_u32(out + 4, packet.client_id);

    uint8_t *cursor = out + kInputHeaderSize;
    for (const pf_input_event &raw : packet.events) {
        const pf_input_event ev = normalize_event(raw);
        put_u32(cursor, ev.sequence);
        cursor[4] = static_cast<uint8_t>(ev.type);
        cursor[5] = static_cast<uint8_t>(ev.pressed != 0 ? 1 : 0);
        put_u16(cursor + 6, static_cast<uint16_t>(ev.flags));
        if (ev.type == PF_INPUT_POINTER_MOTION || ev.type == PF_INPUT_POINTER_RELATIVE
            || ev.type == PF_INPUT_POINTER_WHEEL) {
            put_u32(cursor + 8, float_to_bits(ev.x));
            put_u32(cursor + 12, float_to_bits(ev.y));
        } else {
            put_u32(cursor + 8, ev.code);
            put_u32(cursor + 12, 0);
        }
        cursor += kInputRecordSize;
    }
    return kInputHeaderSize + packet.events.size() * kInputRecordSize;
}

bool parse_input_packet(const uint8_t *data, size_t size, InputPacket &out)
{
    out = {};
    if (data == nullptr || size < kInputHeaderSize) {
        return false;
    }
    if (data[0] != (kMediaMarker | static_cast<uint8_t>(PacketType::input))) {
        return false;
    }
    const size_t count = data[1];
    if (count == 0 || count > kMaxInputEventsPerPacket) {
        return false;
    }
    if (size != kInputHeaderSize + count * kInputRecordSize) {
        return false;
    }

    out.client_id = get_u32(data + 4);
    out.events.reserve(count);
    const uint8_t *cursor = data + kInputHeaderSize;
    for (size_t i = 0; i < count; ++i) {
        pf_input_event ev{};
        ev.sequence = get_u32(cursor);
        const uint8_t raw_type = cursor[4];
        if (raw_type < static_cast<uint8_t>(PF_INPUT_POINTER_MOTION)
            || raw_type > static_cast<uint8_t>(PF_INPUT_POINTER_RELATIVE)) {
            out = {};
            return false;
        }
        ev.type = static_cast<pf_input_event_type>(raw_type);
        ev.pressed = cursor[5] != 0 ? 1u : 0u;
        ev.flags = get_u16(cursor + 6);
        if (ev.type == PF_INPUT_POINTER_MOTION || ev.type == PF_INPUT_POINTER_RELATIVE
            || ev.type == PF_INPUT_POINTER_WHEEL) {
            ev.x = bits_to_float(get_u32(cursor + 8));
            ev.y = bits_to_float(get_u32(cursor + 12));
            ev.pressed = 0;
            ev.flags = 0;
        } else {
            ev.code = get_u32(cursor + 8);
            if (ev.type == PF_INPUT_POINTER_BUTTON) {
                ev.flags = 0;
            } else {
                ev.flags &= PF_KEY_FLAG_REPEAT;
            }
        }
        if (!is_valid_input_event(ev)) {
            out = {};
            return false;
        }
        if (i > 0 && seq_diff(ev.sequence, out.events.back().sequence) <= 0) {
            out = {};
            return false;
        }
        out.events.push_back(ev);
        cursor += kInputRecordSize;
    }
    return true;
}

void write_input_ack(const InputAck &ack, uint8_t *out)
{
    out[0] = kMediaMarker | static_cast<uint8_t>(PacketType::input_ack);
    out[1] = 0;
    out[2] = 0;
    out[3] = 0;
    put_u32(out + 4, ack.client_id);
    put_u32(out + 8, ack.ack_sequence);
}

bool parse_input_ack(const uint8_t *data, size_t size, InputAck &out)
{
    out = {};
    if (data == nullptr || size != kInputAckSize) {
        return false;
    }
    if (data[0] != (kMediaMarker | static_cast<uint8_t>(PacketType::input_ack))) {
        return false;
    }
    out.client_id = get_u32(data + 4);
    out.ack_sequence = get_u32(data + 8);
    return true;
}

void InputSender::reset(uint32_t client_id, uint32_t initial_sequence)
{
    client_id_ = client_id;
    next_sequence_ = initial_sequence;
    has_sent_ = false;
    highest_sent_seq_ = 0;
    last_send_us_ = 0;
    unacked_.clear();
}

size_t InputSender::enqueue(pf_input_event event, int64_t now_us, uint8_t *out_packet)
{
    if (client_id_ == 0 || out_packet == nullptr || !is_valid_input_event(event)) {
        return 0;
    }

    event = normalize_event(event);

    // 若队列尾部有一条尚未进入首包发送窗口（seq > highest_sent_seq_）的相对鼠标位移，
    // 直接把增量无损叠加进去：既不丢任何视角位移，也不修改已发序号载荷（避免对端重复累加），
    // 同时保持与后续按键/点击事件的严格先后顺序。
    if (event.type == PF_INPUT_POINTER_RELATIVE && has_sent_ && !unacked_.empty()
        && unacked_.back().type == PF_INPUT_POINTER_RELATIVE
        && seq_diff(unacked_.back().sequence, highest_sent_seq_) > 0) {
        const float sum_x = unacked_.back().x + event.x;
        const float sum_y = unacked_.back().y + event.y;
        if (std::isfinite(sum_x) && std::isfinite(sum_y)) {
            unacked_.back().x = sum_x;
            unacked_.back().y = sum_y;
            ++coalesced_motion_;
            return build_window_packet(now_us, out_packet);
        }
    }

    event.sequence = next_sequence_++;

    // 单包最多捎带 kMaxInputEventsPerPacket 条。未确认队列已满单包窗口时，
    // 优先淘汰最老的一条绝对指针移动（相对鼠标位移不可丢弃，以免损失 FPS 视角转动），
    // 避免高频绝对鼠标移动把离散按键/点击/滚轮挤出单包冗余窗口。
    if (unacked_.size() >= kMaxInputEventsPerPacket) {
        const auto oldest_motion = std::find_if(unacked_.begin(), unacked_.end(), [](const pf_input_event &item) {
            return item.type == PF_INPUT_POINTER_MOTION;
        });
        if (oldest_motion != unacked_.end()) {
            unacked_.erase(oldest_motion);
            ++coalesced_motion_;
        } else if (unacked_.size() >= kMaxInputPendingBuffer) {
            unacked_.pop_front();
            ++overflow_dropped_;
        }
    }

    unacked_.push_back(event);
    return build_window_packet(now_us, out_packet);
}

InputSender::AckResult InputSender::on_ack(uint32_t ack_sequence, int64_t now_us, uint8_t *out_next_packet)
{
    AckResult result{};
    if (client_id_ == 0 || unacked_.empty() || !has_sent_) {
        return result;
    }
    // 拒绝超出当前已发送最大序号的异常 ACK。
    if (seq_diff(ack_sequence, highest_sent_seq_) > 0) {
        return result;
    }

    while (!unacked_.empty() && seq_diff(unacked_.front().sequence, ack_sequence) <= 0) {
        unacked_.pop_front();
        ++result.newly_acked;
    }

    if (out_next_packet != nullptr && !unacked_.empty()) {
        const size_t window_count = std::min(unacked_.size(), kMaxInputEventsPerPacket);
        const uint32_t window_last_seq = unacked_[window_count - 1].sequence;
        if (seq_diff(window_last_seq, highest_sent_seq_) > 0) {
            result.next_packet_size = build_window_packet(now_us, out_next_packet);
        }
    }
    return result;
}

size_t InputSender::poll_retransmit(int64_t now_us, int64_t rtt_us, uint8_t *out_packet)
{
    if (client_id_ == 0 || unacked_.empty() || out_packet == nullptr) {
        return 0;
    }
    const int64_t interval = rtt_us > 0
        ? std::clamp<int64_t>(rtt_us * 3 / 2 + 10000, kMinRetransmitIntervalUs, kMaxRetransmitIntervalUs)
        : kDefaultRetransmitIntervalUs;
    if (now_us - last_send_us_ < interval) {
        return 0;
    }
    return build_window_packet(now_us, out_packet);
}

size_t InputSender::build_window_packet(int64_t now_us, uint8_t *out_packet)
{
    if (unacked_.empty() || out_packet == nullptr) {
        return 0;
    }
    InputPacket packet;
    packet.client_id = client_id_;
    const size_t count = std::min(unacked_.size(), kMaxInputEventsPerPacket);
    packet.events.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        packet.events.push_back(unacked_[i]);
    }
    const size_t written = write_input_packet(packet, out_packet);
    if (written == 0) {
        return 0;
    }
    last_send_us_ = now_us;
    const uint32_t last_seq = packet.events.back().sequence;
    if (!has_sent_ || seq_diff(last_seq, highest_sent_seq_) > 0) {
        has_sent_ = true;
        highest_sent_seq_ = last_seq;
    }
    return written;
}

void InputReceiver::reset()
{
    has_delivered_ = false;
    last_delivered_ = 0;
}

size_t InputReceiver::accept(const InputPacket &packet, const std::function<void(const pf_input_event &)> &deliver)
{
    size_t delivered = 0;
    for (const pf_input_event &ev : packet.events) {
        if (!has_delivered_ || seq_diff(ev.sequence, last_delivered_) > 0) {
            has_delivered_ = true;
            last_delivered_ = ev.sequence;
            if (deliver) {
                deliver(ev);
            }
            ++delivered;
        }
    }
    return delivered;
}

} // namespace pf::net
