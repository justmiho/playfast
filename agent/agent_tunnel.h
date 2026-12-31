#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <vector>

namespace pf::agent {

inline constexpr uint8_t msg_ws_json = 1;
inline constexpr uint8_t msg_ws_audio = 2;
inline constexpr uint8_t msg_rpc_request = 3;
inline constexpr uint8_t msg_rpc_response = 4;
inline constexpr uint8_t msg_host_status = 5;
inline constexpr uint8_t msg_host_display_sync = 6; // host-internal only, never sent over QUIC
inline constexpr uint8_t msg_host_input_inject = 7; // host-internal only, never sent over QUIC
inline constexpr uint8_t msg_host_input_result = 8; // host-internal only, never sent over QUIC

inline constexpr size_t max_payload_bytes = 262144;
inline constexpr size_t max_queued_messages = 512;
inline constexpr size_t max_host_input_items = 128;

inline constexpr uint8_t host_input_type_mouse = 0;
inline constexpr uint8_t host_input_type_keyboard = 1;

struct HostInputItem {
    uint8_t type = 0;  // host_input_type_mouse or host_input_type_keyboard
    uint32_t flags = 0;
    int32_t a = 0;     // mouse: dx, keyboard: wVk
    int32_t b = 0;     // mouse: dy, keyboard: wScan
    uint32_t data = 0; // mouse: mouseData, keyboard: 0
};

struct HostInputBatch {
    uint32_t request_id = 0;
    std::vector<HostInputItem> items;
};

struct HostInputResult {
    uint32_t request_id = 0;
    uint32_t sent = 0;
    uint32_t win32_error = 0;
};

std::vector<uint8_t> encode_host_input_batch(const HostInputBatch &batch);
bool decode_host_input_batch(std::span<const uint8_t> payload, HostInputBatch &out);
std::vector<uint8_t> encode_host_input_result(const HostInputResult &result);
bool decode_host_input_result(std::span<const uint8_t> payload, HostInputResult &out);

struct TunnelMessage {
    uint8_t kind = 0;
    std::vector<uint8_t> payload;
};

void secure_wipe(std::vector<uint8_t> &buf) noexcept;
void secure_wipe(std::string &buf) noexcept;

// Wire framing for QUIC ControlMessageType::agent_session: [kind:1][payload:N]
std::vector<uint8_t> encode_tunnel_frame(uint8_t kind, std::span<const uint8_t> payload);
bool decode_tunnel_frame(std::span<const uint8_t> frame, uint8_t &out_kind, std::vector<uint8_t> &out_payload);

// Bounded thread-safe FIFO queue for session/host tunnel messages.
// Drops oldest audio frames first when full so JSON/RPC control never stalls.
class TunnelQueue final {
public:
    ~TunnelQueue() { clear(); }

    bool push(uint8_t kind, std::vector<uint8_t> payload);
    bool pop(TunnelMessage &out);
    bool empty() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::deque<TunnelMessage> queue_;
};

} // namespace pf::agent
