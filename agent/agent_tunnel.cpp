#include "agent_tunnel.h"

#include <cstring>
#include <string>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace pf::agent {

void secure_wipe(std::vector<uint8_t> &buf) noexcept
{
    if (!buf.empty()) {
#ifdef _WIN32
        SecureZeroMemory(buf.data(), buf.size());
#else
        volatile uint8_t *p = buf.data();
        for (size_t i = 0; i < buf.size(); ++i) p[i] = 0;
#endif
    }
    buf.clear();
}

void secure_wipe(std::string &buf) noexcept
{
    if (!buf.empty()) {
#ifdef _WIN32
        SecureZeroMemory(buf.data(), buf.size());
#else
        volatile char *p = buf.data();
        for (size_t i = 0; i < buf.size(); ++i) p[i] = 0;
#endif
    }
    buf.clear();
}

std::vector<uint8_t> encode_tunnel_frame(uint8_t kind, std::span<const uint8_t> payload)
{
    if (kind < msg_ws_json || kind > msg_host_status || payload.size() > max_payload_bytes) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(1 + payload.size());
    out.push_back(kind);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

bool decode_tunnel_frame(std::span<const uint8_t> frame, uint8_t &out_kind, std::vector<uint8_t> &out_payload)
{
    if (frame.empty() || frame.size() - 1 > max_payload_bytes) {
        return false;
    }
    const uint8_t kind = frame[0];
    if (kind < msg_ws_json || kind > msg_host_status) {
        return false;
    }
    out_kind = kind;
    out_payload.assign(frame.begin() + 1, frame.end());
    return true;
}

namespace {

constexpr size_t kHostInputHeaderBytes = 6;
constexpr size_t kHostInputItemBytes = 20;
constexpr size_t kHostInputResultBytes = 12;

void append_be16(std::vector<uint8_t> &out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_be32(std::vector<uint8_t> &out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

uint16_t read_be16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

} // namespace

std::vector<uint8_t> encode_host_input_batch(const HostInputBatch &batch)
{
    if (batch.items.empty() || batch.items.size() > max_host_input_items) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(kHostInputHeaderBytes + batch.items.size() * kHostInputItemBytes);
    append_be32(out, batch.request_id);
    append_be16(out, static_cast<uint16_t>(batch.items.size()));
    for (const auto &it : batch.items) {
        if (it.type != host_input_type_mouse && it.type != host_input_type_keyboard) {
            return {};
        }
        out.push_back(it.type);
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        append_be32(out, it.flags);
        append_be32(out, static_cast<uint32_t>(it.a));
        append_be32(out, static_cast<uint32_t>(it.b));
        append_be32(out, it.data);
    }
    return out;
}

bool decode_host_input_batch(std::span<const uint8_t> payload, HostInputBatch &out)
{
    if (payload.size() < kHostInputHeaderBytes) {
        return false;
    }
    const uint32_t req_id = read_be32(payload.data());
    const uint16_t count = read_be16(payload.data() + 4);
    if (count == 0 || count > max_host_input_items) {
        return false;
    }
    const size_t expected = kHostInputHeaderBytes + static_cast<size_t>(count) * kHostInputItemBytes;
    if (payload.size() != expected) {
        return false;
    }
    std::vector<HostInputItem> items;
    items.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *p = payload.data() + kHostInputHeaderBytes + static_cast<size_t>(i) * kHostInputItemBytes;
        const uint8_t type = p[0];
        if (type != host_input_type_mouse && type != host_input_type_keyboard) {
            return false;
        }
        HostInputItem it{};
        it.type = type;
        it.flags = read_be32(p + 4);
        it.a = static_cast<int32_t>(read_be32(p + 8));
        it.b = static_cast<int32_t>(read_be32(p + 12));
        it.data = read_be32(p + 16);
        items.push_back(it);
    }
    out.request_id = req_id;
    out.items = std::move(items);
    return true;
}

std::vector<uint8_t> encode_host_input_result(const HostInputResult &result)
{
    std::vector<uint8_t> out;
    out.reserve(kHostInputResultBytes);
    append_be32(out, result.request_id);
    append_be32(out, result.sent);
    append_be32(out, result.win32_error);
    return out;
}

bool decode_host_input_result(std::span<const uint8_t> payload, HostInputResult &out)
{
    if (payload.size() != kHostInputResultBytes) {
        return false;
    }
    out.request_id = read_be32(payload.data());
    out.sent = read_be32(payload.data() + 4);
    out.win32_error = read_be32(payload.data() + 8);
    return true;
}

bool TunnelQueue::push(uint8_t kind, std::vector<uint8_t> payload)
{
    if (payload.size() > max_payload_bytes) {
        secure_wipe(payload);
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.size() >= max_queued_messages) {
        if (kind == msg_ws_audio) {
            secure_wipe(payload);
            return false;
        }
        bool dropped_audio = false;
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (it->kind == msg_ws_audio) {
                secure_wipe(it->payload);
                queue_.erase(it);
                dropped_audio = true;
                break;
            }
        }
        if (!dropped_audio) {
            secure_wipe(queue_.front().payload);
            queue_.pop_front();
        }
    }
    queue_.push_back({kind, std::move(payload)});
    return true;
}

bool TunnelQueue::pop(TunnelMessage &out)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

bool TunnelQueue::empty() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.empty();
}

void TunnelQueue::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &msg : queue_) {
        secure_wipe(msg.payload);
    }
    queue_.clear();
}

} // namespace pf::agent
