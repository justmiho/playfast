#include "agent_tunnel.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace pf::agent;

#define REQUIRE(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); std::exit(1); } } while (0)

int main()
{
    // 1. Roundtrip framing for all valid message kinds.
    for (uint8_t k = msg_ws_json; k <= msg_host_status; ++k) {
        const std::string body = "{\"type\":\"test\",\"kind\":" + std::to_string(k) + "}";
        const auto encoded = encode_tunnel_frame(
            k, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(body.data()), body.size()));
        REQUIRE(encoded.size() == 1 + body.size());
        REQUIRE(encoded[0] == k);

        uint8_t out_kind = 0;
        std::vector<uint8_t> out_payload;
        REQUIRE(decode_tunnel_frame(encoded, out_kind, out_payload));
        REQUIRE(out_kind == k);
        REQUIRE(out_payload.size() == body.size());
        REQUIRE(std::memcmp(out_payload.data(), body.data(), body.size()) == 0);
    }

    // 2. Reject invalid kind / empty frame / oversized payload.
    {
        uint8_t k = 0;
        std::vector<uint8_t> p;
        REQUIRE(!decode_tunnel_frame({}, k, p));
        const uint8_t bad_kind[2] = {99, 'x'};
        REQUIRE(!decode_tunnel_frame(bad_kind, k, p));
        std::vector<uint8_t> big(max_payload_bytes + 1, 0x41);
        REQUIRE(encode_tunnel_frame(msg_ws_json, big).empty());
    }

    // 3. Queue drops audio before JSON/RPC control messages when full.
    {
        TunnelQueue q;
        for (size_t i = 0; i < max_queued_messages; ++i) {
            REQUIRE(q.push(msg_ws_audio, {static_cast<uint8_t>(i & 0xFF)}));
        }
        REQUIRE(!q.push(msg_ws_audio, {0xFF}));
        REQUIRE(q.push(msg_rpc_request, {'o', 'k'}));

        TunnelMessage m;
        bool saw_rpc = false;
        while (q.pop(m)) {
            if (m.kind == msg_rpc_request) {
                saw_rpc = true;
                REQUIRE(m.payload.size() == 2 && m.payload[0] == 'o' && m.payload[1] == 'k');
            }
        }
        REQUIRE(saw_rpc);
        REQUIRE(q.empty());
    }

    // 4. Secure wipe zeroes buffer.
    {
        std::vector<uint8_t> secret = {'s', 'k', '-', 't', 'e', 's', 't'};
        secure_wipe(secret);
        REQUIRE(secret.empty());
    }

    // 5. Host-internal input proxy message kinds must never cross the QUIC tunnel.
    {
        const uint8_t sample[4] = {1, 2, 3, 4};
        REQUIRE(encode_tunnel_frame(msg_host_display_sync, sample).empty());
        REQUIRE(encode_tunnel_frame(msg_host_input_inject, sample).empty());
        REQUIRE(encode_tunnel_frame(msg_host_input_result, sample).empty());

        uint8_t k = 0;
        std::vector<uint8_t> p;
        const uint8_t wire_inject[2] = {msg_host_input_inject, 0};
        const uint8_t wire_result[2] = {msg_host_input_result, 0};
        REQUIRE(!decode_tunnel_frame(wire_inject, k, p));
        REQUIRE(!decode_tunnel_frame(wire_result, k, p));
    }

    // 6. Host input batch & result binary roundtrip and strict bounds validation.
    {
        HostInputBatch batch{};
        batch.request_id = 0x12345678u;
        batch.items.push_back(HostInputItem{
            host_input_type_mouse,
            0x8001u,   // MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE
            -120,
            45678,
            0xFFFFFF88u, // -120 wheel delta as uint32
        });
        batch.items.push_back(HostInputItem{
            host_input_type_keyboard,
            0x0004u,   // KEYEVENTF_UNICODE
            0,
            0x4E2D,    // '中'
            0,
        });
        const auto encoded = encode_host_input_batch(batch);
        REQUIRE(encoded.size() == 6 + 2 * 20);

        HostInputBatch decoded{};
        REQUIRE(decode_host_input_batch(encoded, decoded));
        REQUIRE(decoded.request_id == batch.request_id);
        REQUIRE(decoded.items.size() == 2);
        REQUIRE(decoded.items[0].type == host_input_type_mouse);
        REQUIRE(decoded.items[0].flags == 0x8001u);
        REQUIRE(decoded.items[0].a == -120);
        REQUIRE(decoded.items[0].b == 45678);
        REQUIRE(decoded.items[0].data == 0xFFFFFF88u);
        REQUIRE(decoded.items[1].type == host_input_type_keyboard);
        REQUIRE(decoded.items[1].flags == 0x0004u);
        REQUIRE(decoded.items[1].a == 0);
        REQUIRE(decoded.items[1].b == 0x4E2D);
        REQUIRE(decoded.items[1].data == 0);

        // Reject truncated, oversized, empty, or invalid-type batches.
        REQUIRE(!decode_host_input_batch(std::span<const uint8_t>(encoded.data(), encoded.size() - 1), decoded));
        HostInputBatch empty_batch{};
        REQUIRE(encode_host_input_batch(empty_batch).empty());
        HostInputBatch bad_type{};
        bad_type.items.push_back(HostInputItem{2, 0, 0, 0, 0});
        REQUIRE(encode_host_input_batch(bad_type).empty());
        HostInputBatch too_many{};
        too_many.items.assign(max_host_input_items + 1, HostInputItem{host_input_type_mouse, 0, 0, 0, 0});
        REQUIRE(encode_host_input_batch(too_many).empty());

        // Result roundtrip.
        const HostInputResult r_in{0x12345678u, 2u, 0u};
        const auto r_enc = encode_host_input_result(r_in);
        REQUIRE(r_enc.size() == 12);
        HostInputResult r_out{};
        REQUIRE(decode_host_input_result(r_enc, r_out));
        REQUIRE(r_out.request_id == r_in.request_id);
        REQUIRE(r_out.sent == r_in.sent);
        REQUIRE(r_out.win32_error == r_in.win32_error);
        REQUIRE(!decode_host_input_result(std::span<const uint8_t>(r_enc.data(), 8), r_out));
    }

    std::puts("agent_tunnel_test: PASS");
    return 0;
}
