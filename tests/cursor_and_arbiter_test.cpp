// M3 第 3 步单元测试：
//   1. 光标形状归一化（COLOR BGRA32、MONOCHROME 1bpp AND+XOR、MASKED_COLOR + 反色描边）
//   2. RGBA32 RLE 压缩/解压与异常截断保护
//   3. CursorTxTracker / CursorRxCache 16 项同步 LRU 缓存命中与驱逐
//   4. 20-bit 扩展控制帧（含 256x256 超大光标帧）、CursorShapeMsg / InputStateMsg 编解码
//   5. QuicControlHost <-> QuicControlClient 控制流端到端光标 & 输入屏蔽状态同步
//   6. LocalInputArbiter 5 秒本地键鼠优先抢占、4px 鼠标微动死区、续期、精确到期与计数
//   7. Windows Raw Input classify_raw_input 双重反自激过滤与 LocalInputMonitor 启停烟雾

#include "net/control_protocol.h"
#include "net/cursor_shape.h"
#include "net/identity.h"
#include "net/input_arbiter.h"
#include "net/quic_control.h"
#include "playfast/core.h"

#if defined(_WIN32)
#  include "win/desktop_util.h"
#  include "win/input_injector.h"
#  include "win/local_input_monitor.h"
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                               \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "FAILED: %s (line %d)\n", #cond, __LINE__);                      \
            ++g_failures;                                                                         \
            return;                                                                               \
        }                                                                                         \
    } while (0)

void test_cursor_normalization()
{
    // 1) COLOR BGRA32 with padded pitch
    {
        const uint32_t w = 2;
        const uint32_t h = 2;
        const uint32_t pitch = 12; // 4 bytes padding per row
        std::vector<uint8_t> bgra(pitch * h, 0xCC);
        // Row 0: (B=10, G=20, R=30, A=255), (B=40, G=50, R=60, A=128)
        bgra[0] = 10; bgra[1] = 20; bgra[2] = 30; bgra[3] = 255;
        bgra[4] = 40; bgra[5] = 50; bgra[6] = 60; bgra[7] = 128;
        // Row 1: (B=1, G=2, R=3, A=4), (B=200, G=210, R=220, A=255)
        bgra[12] = 1; bgra[13] = 2; bgra[14] = 3; bgra[15] = 4;
        bgra[16] = 200; bgra[17] = 210; bgra[18] = 220; bgra[19] = 255;

        pf::net::NormalizedCursor out{};
        CHECK(pf::net::normalize_color_cursor(w, h, pitch, 1, 1, bgra.data(), bgra.size(), out));
        CHECK(out.visible && out.has_shape);
        CHECK(out.width == 2 && out.height == 2);
        CHECK(out.hotspot_x == 1 && out.hotspot_y == 1);
        CHECK(out.rgba.size() == 16);
        CHECK(out.rgba[0] == 30 && out.rgba[1] == 20 && out.rgba[2] == 10 && out.rgba[3] == 255);
        CHECK(out.rgba[4] == 60 && out.rgba[5] == 50 && out.rgba[6] == 40 && out.rgba[7] == 128);
        CHECK(out.rgba[8] == 3 && out.rgba[9] == 2 && out.rgba[10] == 1 && out.rgba[11] == 4);
        CHECK(out.rgba[12] == 220 && out.rgba[13] == 210 && out.rgba[14] == 200 && out.rgba[15] == 255);
        CHECK(out.shape_hash != 0);

        // Oversized dimensions must be rejected.
        CHECK(!pf::net::normalize_color_cursor(300, 1, 1200, 0, 0, bgra.data(), bgra.size(), out));
        CHECK(!pf::net::is_cursor_fully_transparent(out));

        // 100% transparent blank cursor (used by some games to hide cursor) must be detected.
        std::vector<uint8_t> blank_bgra(16 * 16 * 4, 0);
        pf::net::NormalizedCursor blank{};
        CHECK(pf::net::normalize_color_cursor(16, 16, 16 * 4, 0, 0, blank_bgra.data(), blank_bgra.size(), blank));
        CHECK(pf::net::is_cursor_fully_transparent(blank));
        blank.rgba[3] = 1;
        CHECK(!pf::net::is_cursor_fully_transparent(blank));
    }

    // 2) MONOCHROME 1bpp AND + XOR (3x1: transparent, XOR-invert, white; middle invert outlines left pixel)
    {
        // Row width = 3 -> 1 byte per row; raw_height = 2 (top=AND, bottom=XOR)
        // Pixel 0: AND=1, XOR=0 -> transparent (outlined white because adjacent to XOR-invert)
        // Pixel 1: AND=1, XOR=1 -> XOR-invert (black core)
        // Pixel 2: AND=0, XOR=1 -> solid white
        uint8_t mono[2] = {};
        mono[0] = 0b11000000u; // AND mask: 1, 1, 0
        mono[1] = 0b01100000u; // XOR mask: 0, 1, 1

        pf::net::NormalizedCursor out{};
        CHECK(pf::net::normalize_monochrome_cursor(3, 2, 1, 1, 0, mono, sizeof(mono), out));
        CHECK(out.width == 3 && out.height == 1);
        CHECK(out.rgba.size() == 12);
        // Pixel 0: outlined white
        CHECK(out.rgba[0] == 255 && out.rgba[1] == 255 && out.rgba[2] == 255 && out.rgba[3] > 0);
        // Pixel 1: solid black core
        CHECK(out.rgba[4] == 0 && out.rgba[5] == 0 && out.rgba[6] == 0 && out.rgba[7] == 255);
        // Pixel 2: solid white
        CHECK(out.rgba[8] == 255 && out.rgba[9] == 255 && out.rgba[10] == 255 && out.rgba[11] == 255);
    }

    // 3) MASKED_COLOR (mask=0 opaque color, mask=0xFF + RGB=0 transparent, mask=0xFF + RGB!=0 invert)
    {
        uint8_t masked[12] = {
            10,  20,  30,  0x00, // opaque BGR=(10,20,30)
            0,   0,   0,   0xFF, // transparent (becomes outlined because neighbor is invert)
            255, 255, 255, 0xFF, // XOR invert -> black core
        };
        pf::net::NormalizedCursor out{};
        CHECK(pf::net::normalize_masked_color_cursor(3, 1, 12, 0, 0, masked, sizeof(masked), out));
        CHECK(out.rgba[0] == 30 && out.rgba[1] == 20 && out.rgba[2] == 10 && out.rgba[3] == 255);
        CHECK(out.rgba[4] == 255 && out.rgba[5] == 255 && out.rgba[6] == 255 && out.rgba[7] > 0);
        CHECK(out.rgba[8] == 0 && out.rgba[9] == 0 && out.rgba[10] == 0 && out.rgba[11] == 255);
    }
}

void test_rle_codec()
{
    std::vector<uint8_t> rgba(32 * 32 * 4, 0);
    for (size_t p = 0; p < 32 * 32; ++p) {
        if (p < 300) {
            rgba[p * 4 + 0] = 0x11;
            rgba[p * 4 + 1] = 0x22;
            rgba[p * 4 + 2] = 0x33;
            rgba[p * 4 + 3] = 0xFF;
        } else if (p < 500) {
            rgba[p * 4 + 0] = static_cast<uint8_t>(p & 0xFFu);
            rgba[p * 4 + 1] = static_cast<uint8_t>((p * 3) & 0xFFu);
            rgba[p * 4 + 2] = static_cast<uint8_t>((p * 7) & 0xFFu);
            rgba[p * 4 + 3] = 0x80;
        }
    }

    std::vector<uint8_t> encoded;
    pf::net::rle_encode_rgba32(rgba.data(), 32 * 32, encoded);
    CHECK(!encoded.empty() && encoded.size() < rgba.size());

    std::vector<uint8_t> decoded;
    CHECK(pf::net::rle_decode_rgba32(encoded.data(), encoded.size(), 32 * 32, decoded));
    CHECK(decoded == rgba);

    // Truncated stream must fail cleanly.
    CHECK(!pf::net::rle_decode_rgba32(encoded.data(), encoded.size() - 1, 32 * 32, decoded));
    // Wrong expected pixel count must fail.
    CHECK(!pf::net::rle_decode_rgba32(encoded.data(), encoded.size(), 32 * 32 + 1, decoded));
}

pf::net::NormalizedCursor make_solid_cursor(uint8_t r, uint8_t g, uint8_t b, uint32_t w = 16, uint32_t h = 16,
                                            uint32_t hx = 2, uint32_t hy = 3)
{
    pf::net::NormalizedCursor cur{};
    cur.visible = true;
    cur.has_shape = true;
    cur.width = w;
    cur.height = h;
    cur.hotspot_x = hx;
    cur.hotspot_y = hy;
    cur.rgba.resize(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < cur.rgba.size(); i += 4) {
        cur.rgba[i + 0] = r;
        cur.rgba[i + 1] = g;
        cur.rgba[i + 2] = b;
        cur.rgba[i + 3] = 255;
    }
    cur.shape_hash = pf::net::compute_cursor_hash(cur.width, cur.height, cur.hotspot_x, cur.hotspot_y,
                                                  cur.rgba.data(), cur.rgba.size());
    return cur;
}

void test_lru_sync_and_wire_protocol()
{
    pf::net::CursorTxTracker tx;
    pf::net::CursorRxCache rx;

    const auto cur_a = make_solid_cursor(255, 0, 0);
    const auto cur_b = make_solid_cursor(0, 255, 0);

    // First send of A -> full image
    pf::net::CursorShapeMsg msg{};
    CHECK(tx.prepare(cur_a, msg));
    CHECK(msg.has_image && msg.visible && !msg.pixel_data.empty());

    const std::vector<uint8_t> wire_a = pf::net::encode_cursor_shape(msg);
    CHECK(wire_a.size() > pf::net::kControlFrameHeaderSize);
    pf::net::CursorShapeMsg wire_dec{};
    CHECK(pf::net::decode_cursor_shape(wire_a.data() + pf::net::kControlFrameHeaderSize,
                                       wire_a.size() - pf::net::kControlFrameHeaderSize, wire_dec));

    pf::net::NormalizedCursor applied{};
    CHECK(rx.apply(wire_dec, applied));
    CHECK(applied.visible && applied.rgba == cur_a.rgba && applied.hotspot_x == 2 && applied.hotspot_y == 3);

    // Duplicate send of A -> suppressed (no traffic)
    CHECK(!tx.prepare(cur_a, msg));

    // Switch to B -> full image
    CHECK(tx.prepare(cur_b, msg));
    CHECK(msg.has_image);
    CHECK(rx.apply(msg, applied));
    CHECK(applied.rgba == cur_b.rgba);

    // Switch back to A -> cache hit! (has_image == false, pixel_data empty, compact wire frame)
    CHECK(tx.prepare(cur_a, msg));
    CHECK(!msg.has_image && msg.pixel_data.empty());
    const std::vector<uint8_t> wire_hit = pf::net::encode_cursor_shape(msg);
    CHECK(wire_hit.size() == pf::net::kControlFrameHeaderSize + 9); // 4B header + 1B flags + 8B hash = 13B
    CHECK(pf::net::decode_cursor_shape(wire_hit.data() + pf::net::kControlFrameHeaderSize,
                                       wire_hit.size() - pf::net::kControlFrameHeaderSize, wire_dec));
    CHECK(rx.apply(wire_dec, applied));
    CHECK(applied.rgba == cur_a.rgba);

    // Evict B by inserting 16 distinct cursors (cache capacity is 16); B becomes LRU and must be evicted.
    for (uint8_t i = 0; i < 16; ++i) {
        const auto cur_i = make_solid_cursor(i, static_cast<uint8_t>(i * 7), 100);
        CHECK(tx.prepare(cur_i, msg));
        CHECK(msg.has_image);
        CHECK(rx.apply(msg, applied));
    }
    // B was evicted, so re-sending B must send full image rather than stale cache hit.
    CHECK(tx.prepare(cur_b, msg));
    CHECK(msg.has_image);
    CHECK(rx.apply(msg, applied));
    CHECK(applied.rgba == cur_b.rgba);

    // Hidden cursor -> visible=false (without relative_mode, e.g. multi-monitor off-screen)
    pf::net::NormalizedCursor hidden{};
    hidden.visible = false;
    hidden.relative_mode = false;
    hidden.has_shape = false;
    CHECK(tx.prepare(hidden, msg));
    CHECK(!msg.visible && !msg.relative_mode && !msg.has_image && msg.pixel_data.empty());
    CHECK(rx.apply(msg, applied));
    CHECK(!applied.visible && !applied.relative_mode);

    // Transition from hidden-only to hidden + relative_mode=true (FPS game lock) must transmit & roundtrip.
    hidden.relative_mode = true;
    CHECK(tx.prepare(hidden, msg));
    CHECK(!msg.visible && msg.relative_mode);
    {
        const std::vector<uint8_t> wire_rel = pf::net::encode_cursor_shape(msg);
        pf::net::CursorShapeMsg dec_rel{};
        CHECK(pf::net::decode_cursor_shape(wire_rel.data() + pf::net::kControlFrameHeaderSize,
                                           wire_rel.size() - pf::net::kControlFrameHeaderSize, dec_rel));
        CHECK(!dec_rel.visible && dec_rel.relative_mode);
        CHECK(rx.apply(dec_rel, applied));
        CHECK(!applied.visible && applied.relative_mode);
    }

    // Mid-game connect (hidden + relative_mode, no cached shape) -> game restores cursor (Tab/Esc) without shape yet:
    {
        pf::net::CursorTxTracker game_tx;
        pf::net::CursorRxCache game_rx;
        pf::net::NormalizedCursor game_hidden{};
        game_hidden.visible = false;
        game_hidden.relative_mode = true;
        game_hidden.has_shape = false;
        CHECK(game_tx.prepare(game_hidden, msg));
        CHECK(!msg.visible && msg.relative_mode);
        CHECK(game_rx.apply(msg, applied));
        CHECK(!applied.visible && applied.relative_mode);

        pf::net::NormalizedCursor game_restored{};
        game_restored.visible = true;
        game_restored.relative_mode = false;
        game_restored.has_shape = false;
        CHECK(game_tx.prepare(game_restored, msg));
        CHECK(msg.visible && !msg.relative_mode && !msg.has_image && msg.shape_hash == 0);
        CHECK(!game_tx.prepare(game_restored, msg)); // duplicate suppressed
        CHECK(game_rx.apply(msg, applied));
        CHECK(applied.visible && !applied.relative_mode && !applied.has_shape);
    }

    // 20-bit extended control frame: test worst-case 256x256 raw RGBA cursor (> 64 KiB, ~262 KiB)
    {
        pf::net::CursorShapeMsg huge{};
        huge.visible = true;
        huge.has_image = true;
        huge.rle_compressed = false;
        huge.shape_hash = 0x123456789ABCDEF0ull;
        huge.width = 256;
        huge.height = 256;
        huge.hotspot_x = 128;
        huge.hotspot_y = 64;
        huge.pixel_data.resize(256u * 256u * 4u);
        for (size_t i = 0; i < huge.pixel_data.size(); ++i) {
            huge.pixel_data[i] = static_cast<uint8_t>((i * 37u) & 0xFFu);
        }
        const std::vector<uint8_t> framed = pf::net::encode_cursor_shape(huge);
        CHECK(framed.size() > 65535u + pf::net::kControlFrameHeaderSize);
        CHECK(framed.size() - pf::net::kControlFrameHeaderSize <= pf::net::kMaxControlPayload);

        pf::net::ControlFrameDecoder decoder;
        std::vector<pf::net::DecodedControlFrame> frames;
        size_t offset = 0;
        while (offset < framed.size()) {
            const size_t chunk = std::min<size_t>(4099, framed.size() - offset);
            CHECK(decoder.feed(framed.data() + offset, chunk));
            pf::net::DecodedControlFrame f{};
            bool proto_err = false;
            while (decoder.next(f, proto_err)) {
                frames.push_back(std::move(f));
            }
            CHECK(!proto_err);
            offset += chunk;
        }
        CHECK(frames.size() == 1);
        CHECK(frames[0].type == pf::net::ControlMessageType::cursor_shape);
        pf::net::CursorShapeMsg huge_dec{};
        CHECK(pf::net::decode_cursor_shape(frames[0].payload.data(), frames[0].payload.size(), huge_dec));
        CHECK(huge_dec.width == 256 && huge_dec.height == 256 && huge_dec.pixel_data == huge.pixel_data);
    }

    // InputStateMsg roundtrip
    {
        pf::net::InputStateMsg st{};
        st.remote_blocked = true;
        st.reason = pf::net::InputBlockReason::local_user_active;
        st.remaining_ms = 4850;
        const std::vector<uint8_t> framed = pf::net::encode_input_state(st);
        CHECK(framed.size() > pf::net::kControlFrameHeaderSize);
        pf::net::InputStateMsg dec{};
        CHECK(pf::net::decode_input_state(framed.data() + pf::net::kControlFrameHeaderSize,
                                          framed.size() - pf::net::kControlFrameHeaderSize, dec));
        CHECK(dec.remote_blocked == true);
        CHECK(dec.reason == pf::net::InputBlockReason::local_user_active);
        CHECK(dec.remaining_ms == 4850);

        pf::net::InputStateMsg uipi_st{};
        uipi_st.remote_blocked = true;
        uipi_st.reason = pf::net::InputBlockReason::uipi_elevated;
        uipi_st.remaining_ms = 0;
        const std::vector<uint8_t> uipi_framed = pf::net::encode_input_state(uipi_st);
        pf::net::InputStateMsg uipi_dec{};
        CHECK(pf::net::decode_input_state(uipi_framed.data() + pf::net::kControlFrameHeaderSize,
                                          uipi_framed.size() - pf::net::kControlFrameHeaderSize, uipi_dec));
        CHECK(uipi_dec.remote_blocked == true);
        CHECK(uipi_dec.reason == pf::net::InputBlockReason::uipi_elevated);
        CHECK(uipi_dec.remaining_ms == 0);

        pf::net::InputStateMsg inacc_st{};
        inacc_st.remote_blocked = true;
        inacc_st.reason = pf::net::InputBlockReason::desktop_inaccessible;
        inacc_st.remaining_ms = 0;
        const std::vector<uint8_t> inacc_framed = pf::net::encode_input_state(inacc_st);
        pf::net::InputStateMsg inacc_dec{};
        CHECK(pf::net::decode_input_state(inacc_framed.data() + pf::net::kControlFrameHeaderSize,
                                          inacc_framed.size() - pf::net::kControlFrameHeaderSize, inacc_dec));
        CHECK(inacc_dec.remote_blocked == true);
        CHECK(inacc_dec.reason == pf::net::InputBlockReason::desktop_inaccessible);
        CHECK(inacc_dec.remaining_ms == 0);
    }
}

void test_quic_control_cursor_and_input_state_e2e()
{
    pf::net::HostIdentity id{};
    std::string err;
    CHECK(pf::net::generate_ephemeral_identity(id, err));

    pf::net::Endpoint host_ep{};
    pf::net::Endpoint client_ep{};
    CHECK(pf::net::resolve("127.0.0.1", 40100, host_ep, err));
    CHECK(pf::net::resolve("127.0.0.1", 40101, client_ep, err));

    struct WirePacket {
        bool to_host = false;
        std::vector<uint8_t> data;
    };
    std::deque<WirePacket> wire;

    const pf::net::SendDatagramFn host_send = [&](const pf::net::Endpoint &, const uint8_t *d, size_t n) {
        wire.push_back({false, std::vector<uint8_t>(d, d + n)});
    };
    const pf::net::SendDatagramFn client_send = [&](const pf::net::Endpoint &, const uint8_t *d, size_t n) {
        wire.push_back({true, std::vector<uint8_t>(d, d + n)});
    };

    bool host_authed = false;
    pf::net::QuicHostConfig hcfg;
    hcfg.local = host_ep;
    hcfg.identity = id;
    hcfg.host_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    hcfg.default_bitrate_kbps = 20000;

    pf::net::QuicHostCallbacks hcb;
    hcb.on_authenticated = [&](const pf::net::AuthenticatedPeer &) { host_authed = true; };

    pf::net::QuicControlHost host;
    CHECK(host.start(hcfg, std::move(hcb), err));

    std::vector<pf::net::CursorShapeMsg> rx_cursors;
    std::vector<pf::net::InputStateMsg> rx_states;

    pf::net::QuicClientConfig ccfg;
    ccfg.local = client_ep;
    ccfg.remote = host_ep;
    ccfg.access_code = id.access_code;
    ccfg.client_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    ccfg.media_client_id = 12345;
    ccfg.on_cursor_shape = [&](const pf::net::CursorShapeMsg &m) { rx_cursors.push_back(m); };
    ccfg.on_input_state = [&](const pf::net::InputStateMsg &m) { rx_states.push_back(m); };

    pf::net::QuicControlClient client;
    uint64_t ts_ns = 1000000000ull;
    CHECK(client.start(ccfg, ts_ns, client_send, err));

    auto pump = [&](int max_steps) {
        for (int i = 0; i < max_steps; ++i) {
            ts_ns += 5000000ull; // +5 ms
            bool progressed = false;
            while (!wire.empty()) {
                WirePacket pkt = std::move(wire.front());
                wire.pop_front();
                progressed = true;
                if (pkt.to_host) {
                    host.on_packet(client_ep, pkt.data.data(), pkt.data.size(), ts_ns, host_send);
                } else {
                    client.on_packet(host_ep, pkt.data.data(), pkt.data.size(), ts_ns, client_send);
                }
            }
            host.tick(ts_ns, host_send);
            client.tick(ts_ns, client_send);
            if (!progressed && wire.empty()) {
                break;
            }
        }
    };

    pump(40);
    CHECK(host_authed);
    CHECK(client.state() == pf::net::QuicControlClient::State::authenticated);

    // Send 3 cursor updates (A full, B full, A cache hit) + 2 input states (blocked 5000ms -> unblocked)
    pf::net::CursorTxTracker tx;
    pf::net::CursorRxCache rx;
    const auto cur_a = make_solid_cursor(10, 20, 30, 32, 32, 4, 5);
    const auto cur_b = make_solid_cursor(200, 100, 50, 24, 24, 1, 2);

    pf::net::CursorShapeMsg m1{};
    pf::net::CursorShapeMsg m2{};
    pf::net::CursorShapeMsg m3{};
    CHECK(tx.prepare(cur_a, m1));
    CHECK(tx.prepare(cur_b, m2));
    CHECK(tx.prepare(cur_a, m3));
    CHECK(!m3.has_image);

    CHECK(host.send_cursor_shape(m1, ts_ns, host_send));
    CHECK(host.send_cursor_shape(m2, ts_ns, host_send));
    CHECK(host.send_cursor_shape(m3, ts_ns, host_send));

    pf::net::InputStateMsg s1{};
    s1.remote_blocked = true;
    s1.reason = pf::net::InputBlockReason::local_user_active;
    s1.remaining_ms = 5000;
    CHECK(host.send_input_state(s1, ts_ns, host_send));

    pf::net::InputStateMsg s2{};
    s2.remote_blocked = false;
    s2.reason = pf::net::InputBlockReason::none;
    s2.remaining_ms = 0;
    CHECK(host.send_input_state(s2, ts_ns, host_send));

    pump(40);

    CHECK(rx_cursors.size() == 3);
    pf::net::NormalizedCursor applied{};
    CHECK(rx.apply(rx_cursors[0], applied) && applied.rgba == cur_a.rgba);
    CHECK(rx.apply(rx_cursors[1], applied) && applied.rgba == cur_b.rgba);
    CHECK(!rx_cursors[2].has_image);
    CHECK(rx.apply(rx_cursors[2], applied) && applied.rgba == cur_a.rgba);

    CHECK(rx_states.size() == 2);
    CHECK(rx_states[0].remote_blocked && rx_states[0].reason == pf::net::InputBlockReason::local_user_active
          && rx_states[0].remaining_ms == 5000);
    CHECK(!rx_states[1].remote_blocked && rx_states[1].reason == pf::net::InputBlockReason::none);
}

void test_local_input_arbiter()
{
    pf::net::LocalInputArbiter arb(5000000); // 5 seconds

    int64_t t = 1000000;
    CHECK(arb.allow_remote(t));
    CHECK(!arb.snapshot(t).blocked);

    // 1) Small mouse jitter (< 4 px Manhattan) should NOT trigger preemption.
    CHECK(!arb.on_local_mouse_motion(1, 0, t + 10000));
    CHECK(!arb.on_local_mouse_motion(0, -2, t + 50000));
    CHECK(arb.allow_remote(t + 60000));

    // After > 300 ms quiet window, accumulator resets, so another 3 px still does not trigger.
    CHECK(!arb.on_local_mouse_motion(2, 1, t + 450000));
    CHECK(arb.allow_remote(t + 460000));

    // 1 more px within 300 ms reaches 4 px -> triggers 5 s hold immediately!
    t += 500000;
    CHECK(arb.on_local_mouse_motion(1, 0, t));
    CHECK(!arb.allow_remote(t));
    CHECK(!arb.allow_remote(t + 4999000));
    {
        const auto snap = arb.snapshot(t + 4999000);
        CHECK(snap.blocked);
        CHECK(snap.remaining_ms == 1);
        CHECK(snap.preemptions == 1);
        CHECK(snap.suppressed_events == 2);
    }

    // Continuous local motion while active (even 1 px) refreshes the 5 s window, without adding preemption count.
    CHECK(!arb.on_local_mouse_motion(1, 0, t + 4000000));
    CHECK(!arb.allow_remote(t + 8999000));
    CHECK(arb.allow_remote(t + 9000000)); // Exactly 5.0 s after last local activity -> resumed!
    {
        const auto snap = arb.snapshot(t + 9000000);
        CHECK(!snap.blocked);
        CHECK(snap.remaining_ms == 0);
        CHECK(snap.preemptions == 1);
        CHECK(snap.suppressed_events == 3);
    }

    // 2) Discrete input (keyboard / mouse button / wheel) triggers immediately with 0 deadzone.
    t += 10000000;
    CHECK(arb.on_local_discrete_input(t));
    CHECK(!arb.allow_remote(t + 100));
    CHECK(arb.snapshot(t + 100).preemptions == 2);

    // 3) Reset on reconnect clears active hold immediately.
    arb.reset_active_hold();
    CHECK(arb.allow_remote(t + 200));

    // 4) Hold duration == 0 disables preemption completely.
    arb.set_hold_duration_us(0);
    CHECK(!arb.on_local_discrete_input(t + 300));
    CHECK(arb.allow_remote(t + 300));
}

#if defined(_WIN32)
void test_raw_input_filter_and_monitor()
{
    pf::win::RawMouseBaseline base{};
    int32_t dx = 0;
    int32_t dy = 0;

    // 1) hDevice == NULL (SendInput injected) -> MUST be ignored!
    {
        RAWINPUT raw{};
        raw.header.dwType = RIM_TYPEKEYBOARD;
        raw.header.hDevice = nullptr;
        raw.data.keyboard.VKey = 'A';
        CHECK(pf::win::classify_raw_input(raw, base, dx, dy) == pf::win::LocalInputKind::none);

        RAWINPUT ms{};
        ms.header.dwType = RIM_TYPEMOUSE;
        ms.header.hDevice = nullptr;
        ms.data.mouse.lLastX = 50;
        ms.data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN;
        CHECK(pf::win::classify_raw_input(ms, base, dx, dy) == pf::win::LocalInputKind::none);
    }

    HANDLE fake_device = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0x1234));

    // 2) Non-null hDevice but tagged with kInjectedInputTag -> MUST be ignored!
    {
        RAWINPUT kb{};
        kb.header.dwType = RIM_TYPEKEYBOARD;
        kb.header.hDevice = fake_device;
        kb.data.keyboard.VKey = 'B';
        kb.data.keyboard.ExtraInformation = static_cast<ULONG>(pf::win::kInjectedInputTag);
        CHECK(pf::win::classify_raw_input(kb, base, dx, dy) == pf::win::LocalInputKind::none);

        RAWINPUT ms{};
        ms.header.dwType = RIM_TYPEMOUSE;
        ms.header.hDevice = fake_device;
        ms.data.mouse.lLastX = 20;
        ms.data.mouse.ulExtraInformation = static_cast<ULONG>(pf::win::kInjectedInputTag);
        CHECK(pf::win::classify_raw_input(ms, base, dx, dy) == pf::win::LocalInputKind::none);
    }

    // 3) Real physical keyboard & mouse events
    {
        RAWINPUT kb{};
        kb.header.dwType = RIM_TYPEKEYBOARD;
        kb.header.hDevice = fake_device;
        kb.data.keyboard.VKey = VK_SPACE;
        CHECK(pf::win::classify_raw_input(kb, base, dx, dy) == pf::win::LocalInputKind::discrete);

        // 0xFF prefix placeholder ignored
        kb.data.keyboard.VKey = 0xFF;
        CHECK(pf::win::classify_raw_input(kb, base, dx, dy) == pf::win::LocalInputKind::none);

        // Relative mouse move
        RAWINPUT ms{};
        ms.header.dwType = RIM_TYPEMOUSE;
        ms.header.hDevice = fake_device;
        ms.data.mouse.lLastX = -12;
        ms.data.mouse.lLastY = 7;
        CHECK(pf::win::classify_raw_input(ms, base, dx, dy) == pf::win::LocalInputKind::mouse_motion);
        CHECK(dx == -12 && dy == 7);

        // Mouse button press
        ms.data.mouse.usButtonFlags = RI_MOUSE_RIGHT_BUTTON_DOWN;
        CHECK(pf::win::classify_raw_input(ms, base, dx, dy) == pf::win::LocalInputKind::discrete);

        // Absolute mouse move (first sample establishes baseline, second yields delta)
        RAWINPUT abs1{};
        abs1.header.dwType = RIM_TYPEMOUSE;
        abs1.header.hDevice = fake_device;
        abs1.data.mouse.usFlags = MOUSE_MOVE_ABSOLUTE;
        abs1.data.mouse.lLastX = 10000;
        abs1.data.mouse.lLastY = 20000;
        CHECK(pf::win::classify_raw_input(abs1, base, dx, dy) == pf::win::LocalInputKind::none);

        RAWINPUT abs2 = abs1;
        abs2.data.mouse.lLastX = 10320;
        abs2.data.mouse.lLastY = 19680;
        CHECK(pf::win::classify_raw_input(abs2, base, dx, dy) == pf::win::LocalInputKind::mouse_motion);
        CHECK(dx == 10 && dy == -10);
    }

    // 4) LocalInputMonitor real start/stop smoke test
    {
        pf::win::LocalInputMonitor monitor;
        std::string err;
        CHECK(monitor.start([](pf::win::LocalInputKind, int32_t, int32_t) {}, err));
        CHECK(monitor.running());
        monitor.stop();
        CHECK(!monitor.running());
    }

    // 5) Process integrity, UIPI window helper & virtual desktop helper sanity check
    {
        pf::win::ensure_thread_per_monitor_dpi_aware();
        CHECK(pf::win::current_process_integrity_rid() >= SECURITY_MANDATORY_LOW_RID);
        CHECK(!pf::win::is_window_elevated_above_self(nullptr));
        CHECK(!pf::win::is_shell_desktop_window(nullptr));
        if (const HWND shell = GetShellWindow(); shell != nullptr) {
            CHECK(pf::win::is_shell_desktop_window(shell));
        }
        const RECT virt = pf::win::query_virtual_desktop_rect();
        CHECK(virt.right > virt.left && virt.bottom > virt.top);
    }
}
#endif

} // namespace

int main()
{
    test_cursor_normalization();
    test_rle_codec();
    test_lru_sync_and_wire_protocol();
    test_quic_control_cursor_and_input_state_e2e();
    test_local_input_arbiter();
#if defined(_WIN32)
    test_raw_input_filter_and_monitor();
#endif

    if (g_failures != 0) {
        std::fprintf(stderr, "cursor_and_arbiter_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::puts("cursor_and_arbiter_test passed");
    return 0;
}
