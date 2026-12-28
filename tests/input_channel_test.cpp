// M2 第 7 步：输入通道单元测试 + 双向 AES-256-GCM 加密模拟 + 真实双端 UDP 端到端输入测试。

#include "net/input_channel.h"
#include "net/media_crypto.h"
#include "net/media_packet.h"
#include "playfast/core.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  include "win/input_injector.h"
#  include <d3d11.h>
#  include <wrl/client.h>
#endif

namespace {

int failures = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__);       \
            ++failures;                                                                    \
            return;                                                                        \
        }                                                                                  \
    } while (0)

pf_input_event make_motion(float x, float y)
{
    pf_input_event ev{};
    ev.type = PF_INPUT_POINTER_MOTION;
    ev.x = x;
    ev.y = y;
    return ev;
}

pf_input_event make_relative(float dx, float dy)
{
    pf_input_event ev{};
    ev.type = PF_INPUT_POINTER_RELATIVE;
    ev.x = dx;
    ev.y = dy;
    return ev;
}

pf_input_event make_button(pf_mouse_button btn, bool pressed)
{
    pf_input_event ev{};
    ev.type = PF_INPUT_POINTER_BUTTON;
    ev.code = static_cast<uint32_t>(btn);
    ev.pressed = pressed ? 1u : 0u;
    return ev;
}

pf_input_event make_wheel(float dx, float dy)
{
    pf_input_event ev{};
    ev.type = PF_INPUT_POINTER_WHEEL;
    ev.x = dx;
    ev.y = dy;
    return ev;
}

pf_input_event make_key(uint32_t scancode, bool pressed, uint32_t flags = 0)
{
    pf_input_event ev{};
    ev.type = PF_INPUT_KEY;
    ev.code = scancode;
    ev.pressed = pressed ? 1u : 0u;
    ev.flags = flags;
    return ev;
}

bool same_payload(const pf_input_event &a, const pf_input_event &b)
{
    if (a.type != b.type) {
        return false;
    }
    switch (a.type) {
    case PF_INPUT_POINTER_MOTION:
    case PF_INPUT_POINTER_RELATIVE:
    case PF_INPUT_POINTER_WHEEL:
        return a.x == b.x && a.y == b.y;
    case PF_INPUT_POINTER_BUTTON:
        return a.code == b.code && a.pressed == b.pressed;
    case PF_INPUT_KEY:
        return a.code == b.code && a.pressed == b.pressed && a.flags == b.flags;
    }
    return false;
}

// 1. 序列化 / 解析往返、分类与畸形包拒绝。
void test_wire_format_and_validation()
{
    pf::net::InputPacket pkt;
    pkt.client_id = 0x12345678u;

    pf_input_event e1 = make_motion(640.5f, 360.25f);
    e1.sequence = 10;
    pf_input_event e2 = make_button(PF_MOUSE_BUTTON_RIGHT, true);
    e2.sequence = 11;
    pf_input_event e3 = make_wheel(-0.5f, 3.25f);
    e3.sequence = 12;
    pf_input_event e4 = make_key(4u /* HID 'A' */, true, PF_KEY_FLAG_REPEAT);
    e4.sequence = 13;
    pf_input_event e5 = make_relative(-17.5f, 24.25f);
    e5.sequence = 14;
    pkt.events = {e1, e2, e3, e4, e5};

    uint8_t buf[pf::net::kMaxInputPacketSize];
    const size_t n = pf::net::write_input_packet(pkt, buf);
    CHECK(n == pf::net::kInputHeaderSize + 5 * pf::net::kInputRecordSize);

    pf::net::PacketType type{};
    CHECK(pf::net::classify(buf, n, type));
    CHECK(type == pf::net::PacketType::input);

    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(buf, n, parsed));
    CHECK(parsed.client_id == pkt.client_id);
    CHECK(parsed.events.size() == 5);
    for (size_t i = 0; i < 5; ++i) {
        CHECK(parsed.events[i].sequence == pkt.events[i].sequence);
        CHECK(same_payload(parsed.events[i], pkt.events[i]));
    }

    // 截断或额外尾字节必须拒绝。
    CHECK(!pf::net::parse_input_packet(buf, n - 1, parsed));
    uint8_t oversize[pf::net::kMaxInputPacketSize + 4] = {};
    std::memcpy(oversize, buf, n);
    CHECK(!pf::net::parse_input_packet(oversize, n + 1, parsed));

    // count = 0 或超上限必须拒绝。
    buf[1] = 0;
    CHECK(!pf::net::parse_input_packet(buf, pf::net::kInputHeaderSize, parsed));
    buf[1] = static_cast<uint8_t>(pf::net::kMaxInputEventsPerPacket + 1);
    CHECK(!pf::net::parse_input_packet(buf, n, parsed));

    // 序号不严格递增必须拒绝（写入与解析两层均拦）。
    pf::net::InputPacket non_mono = pkt;
    non_mono.events[2].sequence = non_mono.events[1].sequence;
    CHECK(pf::net::write_input_packet(non_mono, buf) == 0);

    // 畸形坐标 / 键码 / 按钮码必须拒绝。
    pf::net::InputPacket bad = pkt;
    bad.events = {make_motion(std::numeric_limits<float>::quiet_NaN(), 1.0f)};
    bad.events[0].sequence = 1;
    CHECK(pf::net::write_input_packet(bad, buf) == 0);

    bad.events = {make_relative(1.0f, std::numeric_limits<float>::infinity())};
    bad.events[0].sequence = 1;
    CHECK(pf::net::write_input_packet(bad, buf) == 0);

    bad.events = {make_button(static_cast<pf_mouse_button>(99), true)};
    bad.events[0].sequence = 1;
    CHECK(pf::net::write_input_packet(bad, buf) == 0);

    bad.events = {make_key(0, true)};
    bad.events[0].sequence = 1;
    CHECK(pf::net::write_input_packet(bad, buf) == 0);

    // InputAck 往返。
    pf::net::InputAck ack{0xDEADBEEFu, 4242u};
    uint8_t ack_buf[pf::net::kInputAckSize];
    pf::net::write_input_ack(ack, ack_buf);
    CHECK(pf::net::classify(ack_buf, sizeof(ack_buf), type));
    CHECK(type == pf::net::PacketType::input_ack);

    pf::net::InputAck parsed_ack;
    CHECK(pf::net::parse_input_ack(ack_buf, sizeof(ack_buf), parsed_ack));
    CHECK(parsed_ack.client_id == ack.client_id);
    CHECK(parsed_ack.ack_sequence == ack.ack_sequence);
    CHECK(!pf::net::parse_input_ack(ack_buf, sizeof(ack_buf) - 1, parsed_ack));
}

// 2. 连续丢包免等待重传：丢掉前 9 个包，第 10 个包一次补齐全部 10 条事件。
void test_loss_recovery_without_retransmit_wait()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(1001);

    uint8_t pkt[pf::net::kMaxInputPacketSize];
    size_t last_size = 0;
    std::vector<pf_input_event> sent;
    for (int i = 0; i < 10; ++i) {
        const pf_input_event ev = (i % 2 == 0) ? make_key(static_cast<uint32_t>(4 + i), true)
                                               : make_button(PF_MOUSE_BUTTON_LEFT, i % 4 == 1);
        sent.push_back(ev);
        last_size = sender.enqueue(ev, 1000 * (i + 1), pkt);
        CHECK(last_size > 0);
    }
    CHECK(sender.unacked_count() == 10);

    // 只把第 10 个包投递给接收端（前 9 个全丢）。
    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(pkt, last_size, parsed));
    CHECK(parsed.events.size() == 10);

    std::vector<pf_input_event> delivered;
    const size_t n = receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    CHECK(n == 10);
    CHECK(delivered.size() == 10);
    CHECK(receiver.has_delivered() && receiver.last_delivered_sequence() == 10);
    for (size_t i = 0; i < 10; ++i) {
        CHECK(delivered[i].sequence == i + 1);
        CHECK(same_payload(delivered[i], sent[i]));
    }

    // 确认后未确认队列清空。
    uint8_t next_pkt[pf::net::kMaxInputPacketSize];
    const auto ack_res = sender.on_ack(receiver.last_delivered_sequence(), 20000, next_pkt);
    CHECK(ack_res.newly_acked == 10);
    CHECK(ack_res.next_packet_size == 0);
    CHECK(!sender.has_unacked());
}

// 3. 乱序与重复投递：严格保序、零重复。
void test_reorder_and_duplicate()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(2002);

    std::vector<std::vector<uint8_t>> wire;
    for (uint32_t i = 0; i < 4; ++i) {
        uint8_t pkt[pf::net::kMaxInputPacketSize];
        const size_t sz = sender.enqueue(make_key(10 + i, i % 2 == 0), 1000 * (i + 1), pkt);
        CHECK(sz > 0);
        wire.emplace_back(pkt, pkt + sz);
    }

    // 乱序 + 重复投递：包 3 -> 包 1 -> 包 3(重复) -> 包 2 -> 包 4 -> 包 4(重复)。
    const size_t order[] = {2, 0, 2, 1, 3, 3};
    std::vector<pf_input_event> delivered;
    for (const size_t idx : order) {
        pf::net::InputPacket parsed;
        CHECK(pf::net::parse_input_packet(wire[idx].data(), wire[idx].size(), parsed));
        receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    }
    CHECK(delivered.size() == 4);
    for (uint32_t i = 0; i < 4; ++i) {
        CHECK(delivered[i].sequence == i + 1);
        CHECK(delivered[i].code == 10 + i);
    }
}

// 4. 尾部松键丢包 + 停手超时补发（防粘键）。
void test_tail_retransmit_prevents_stuck_key()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(3003);

    uint8_t pkt[pf::net::kMaxInputPacketSize];
    // 第 1 条 KEY_DOWN 送达并确认。
    const size_t sz1 = sender.enqueue(make_key(4, true), 100000, pkt);
    CHECK(sz1 > 0);
    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(pkt, sz1, parsed));
    std::vector<pf_input_event> delivered;
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    CHECK(sender.on_ack(receiver.last_delivered_sequence(), 105000, nullptr).newly_acked == 1);

    // 第 2 条 KEY_UP 发出的包直接丢了，之后不再有任何新输入。
    const size_t sz2 = sender.enqueue(make_key(4, false), 110000, pkt);
    CHECK(sz2 > 0);
    CHECK(sender.has_unacked());

    // 未到重传间隔时不发。
    CHECK(sender.poll_retransmit(115000, 10000, pkt) == 0);
    // 超过 rtt*1.5 + 10ms = 25ms 后触发补发。
    const size_t retry_sz = sender.poll_retransmit(136000, 10000, pkt);
    CHECK(retry_sz > 0);
    CHECK(pf::net::parse_input_packet(pkt, retry_sz, parsed));
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });

    CHECK(delivered.size() == 2);
    CHECK(delivered[0].pressed == 1u && delivered[1].pressed == 0u);

    CHECK(sender.on_ack(receiver.last_delivered_sequence(), 140000, nullptr).newly_acked == 1);
    CHECK(!sender.has_unacked());
    // 确认后不再重传。
    CHECK(sender.poll_retransmit(500000, 10000, pkt) == 0);
}

// 5. 高频鼠标移动不挤掉离散按键/点击事件。
void test_high_rate_motion_protects_discrete_events()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(4004);

    uint8_t pkt[pf::net::kMaxInputPacketSize];
    size_t last_size = 0;

    // 先按 Ctrl 和左键，接着在没有收到任何 ACK 的情况下连发 80 次高频移动，再松开 Ctrl 和左键。
    last_size = sender.enqueue(make_key(224 /* LCTRL */, true), 1000, pkt);
    last_size = sender.enqueue(make_button(PF_MOUSE_BUTTON_LEFT, true), 2000, pkt);
    for (int i = 0; i < 80; ++i) {
        last_size = sender.enqueue(make_motion(static_cast<float>(100 + i), static_cast<float>(200 + i)),
                                   3000 + i * 1000, pkt);
    }
    last_size = sender.enqueue(make_button(PF_MOUSE_BUTTON_LEFT, false), 90000, pkt);
    last_size = sender.enqueue(make_key(224 /* LCTRL */, false), 91000, pkt);
    CHECK(last_size > 0);
    CHECK(sender.dropped_motion_coalesced() > 0);
    CHECK(sender.dropped_overflow() == 0);

    // 哪怕前面 83 个包全丢，只到最后一个包：4 条离散按键/点击全部完好，且最后一次鼠标位置也在！
    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(pkt, last_size, parsed));
    CHECK(parsed.events.size() == pf::net::kMaxInputEventsPerPacket);

    std::vector<pf_input_event> delivered;
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });

    int key_down = 0;
    int key_up = 0;
    int btn_down = 0;
    int btn_up = 0;
    float last_x = -1.0f;
    for (const pf_input_event &ev : delivered) {
        if (ev.type == PF_INPUT_KEY && ev.code == 224) {
            ev.pressed != 0 ? ++key_down : ++key_up;
        } else if (ev.type == PF_INPUT_POINTER_BUTTON && ev.code == PF_MOUSE_BUTTON_LEFT) {
            ev.pressed != 0 ? ++btn_down : ++btn_up;
        } else if (ev.type == PF_INPUT_POINTER_MOTION) {
            last_x = ev.x;
        }
    }
    CHECK(key_down == 1 && key_up == 1 && btn_down == 1 && btn_up == 1);
    CHECK(last_x == 179.0f);
}

// 5b. 高频相对鼠标位移超窗时无损叠加尾部未发事件，绝不丢位移、不重复计数，且与点击保持严格先后顺序。
void test_relative_motion_lossless_coalescing()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(4545);

    uint8_t pkt[pf::net::kMaxInputPacketSize];
    std::vector<std::vector<uint8_t>> captured_pkts;

    // 连续发 40 条相对位移（前 32 条在首窗内，后 8 条落在未发尾部并无损累加到第 33 条），
    // 再按一次左键，再发 10 条相对位移（无损累加到点击后的第 35 条）。
    double expected_before_click_dx = 0.0;
    double expected_before_click_dy = 0.0;
    for (int i = 1; i <= 40; ++i) {
        const float dx = static_cast<float>(i);
        const float dy = static_cast<float>(-i * 2);
        expected_before_click_dx += dx;
        expected_before_click_dy += dy;
        const size_t sz = sender.enqueue(make_relative(dx, dy), 1000 * i, pkt);
        CHECK(sz > 0);
        if (i == 10 || i == 32 || i == 40) {
            captured_pkts.emplace_back(pkt, pkt + sz);
        }
    }
    CHECK(sender.enqueue(make_button(PF_MOUSE_BUTTON_LEFT, true), 50000, pkt) > 0);
    double expected_after_click_dx = 0.0;
    double expected_after_click_dy = 0.0;
    for (int i = 1; i <= 10; ++i) {
        const float dx = 3.0f;
        const float dy = 4.0f;
        expected_after_click_dx += dx;
        expected_after_click_dy += dy;
        const size_t sz = sender.enqueue(make_relative(dx, dy), 51000 + i * 1000, pkt);
        CHECK(sz > 0);
        if (i == 10) {
            captured_pkts.emplace_back(pkt, pkt + sz);
        }
    }
    CHECK(sender.dropped_motion_coalesced() > 0);
    CHECK(sender.dropped_overflow() == 0);

    // 即使早期包与最终包全部到达，接收端也不能重复计数。
    std::vector<pf_input_event> delivered;
    for (const auto &raw : captured_pkts) {
        pf::net::InputPacket parsed;
        CHECK(pf::net::parse_input_packet(raw.data(), raw.size(), parsed));
        receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    }
    CHECK(delivered.size() == pf::net::kMaxInputEventsPerPacket);

    // 回 ACK 后接力发出合并后的尾部相对位移 + 点击 + 点击后的相对位移。
    uint8_t next_pkt[pf::net::kMaxInputPacketSize];
    const auto ack1 = sender.on_ack(receiver.last_delivered_sequence(), 80000, next_pkt);
    CHECK(ack1.newly_acked == pf::net::kMaxInputEventsPerPacket);
    CHECK(ack1.next_packet_size > 0);

    pf::net::InputPacket tail;
    CHECK(pf::net::parse_input_packet(next_pkt, ack1.next_packet_size, tail));
    receiver.accept(tail, [&](const pf_input_event &ev) { delivered.push_back(ev); });

    const auto ack2 = sender.on_ack(receiver.last_delivered_sequence(), 90000, next_pkt);
    CHECK(ack2.next_packet_size == 0);
    CHECK(!sender.has_unacked());

    double got_before_dx = 0.0;
    double got_before_dy = 0.0;
    double got_after_dx = 0.0;
    double got_after_dy = 0.0;
    int clicks = 0;
    for (const pf_input_event &ev : delivered) {
        if (ev.type == PF_INPUT_POINTER_BUTTON) {
            ++clicks;
        } else if (ev.type == PF_INPUT_POINTER_RELATIVE) {
            if (clicks == 0) {
                got_before_dx += ev.x;
                got_before_dy += ev.y;
            } else {
                got_after_dx += ev.x;
                got_after_dy += ev.y;
            }
        }
    }
    CHECK(clicks == 1);
    CHECK(std::abs(got_before_dx - expected_before_click_dx) < 1e-4);
    CHECK(std::abs(got_before_dy - expected_before_click_dy) < 1e-4);
    CHECK(std::abs(got_after_dx - expected_after_click_dx) < 1e-4);
    CHECK(std::abs(got_after_dy - expected_after_click_dy) < 1e-4);
}

// 6. 单次爆发超过 kMaxInputEventsPerPacket 条全离散按键：收到第一批 ACK 立刻接力发第二批。
void test_discrete_burst_relay_on_ack()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(5005);

    constexpr uint32_t kTotal = 50;
    uint8_t pkt[pf::net::kMaxInputPacketSize];
    size_t sz = 0;
    for (uint32_t i = 0; i < kTotal; ++i) {
        sz = sender.enqueue(make_key(4 + (i % 26), i % 2 == 0), 1000 * (i + 1), pkt);
        CHECK(sz > 0);
    }
    CHECK(sender.unacked_count() == kTotal);
    CHECK(sender.dropped_overflow() == 0);

    // 投递前 32 条。
    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(pkt, sz, parsed));
    CHECK(parsed.events.size() == pf::net::kMaxInputEventsPerPacket);

    std::vector<pf_input_event> delivered;
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    CHECK(delivered.size() == pf::net::kMaxInputEventsPerPacket);

    // 收到 ack=32 后，on_ack 立刻产出接力包 [33..50]。
    uint8_t next_pkt[pf::net::kMaxInputPacketSize];
    const auto ack1 = sender.on_ack(receiver.last_delivered_sequence(), 100000, next_pkt);
    CHECK(ack1.newly_acked == pf::net::kMaxInputEventsPerPacket);
    CHECK(ack1.next_packet_size > 0);

    CHECK(pf::net::parse_input_packet(next_pkt, ack1.next_packet_size, parsed));
    CHECK(parsed.events.size() == kTotal - pf::net::kMaxInputEventsPerPacket);
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    CHECK(delivered.size() == kTotal);

    const auto ack2 = sender.on_ack(receiver.last_delivered_sequence(), 110000, next_pkt);
    CHECK(ack2.newly_acked == kTotal - pf::net::kMaxInputEventsPerPacket);
    CHECK(ack2.next_packet_size == 0);
    CHECK(!sender.has_unacked());

    for (uint32_t i = 0; i < kTotal; ++i) {
        CHECK(delivered[i].sequence == i + 1);
    }
}

// 7. 32 位序号跨越 UINT32_MAX -> 0 回绕测试与非法超前 ACK 拦截。
void test_sequence_wraparound_and_bogus_ack()
{
    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(6006, 0xFFFFFFFCu);

    uint8_t pkt[pf::net::kMaxInputPacketSize];
    size_t last_sz = 0;
    for (uint32_t i = 0; i < 10; ++i) {
        last_sz = sender.enqueue(make_key(4 + i, true), 1000 * (i + 1), pkt);
        CHECK(last_sz > 0);
    }

    // 超前于已发序号的伪造 ACK 必须被忽略（highest_sent = 5，伪造 100）。
    CHECK(sender.on_ack(100u, 20000, nullptr).newly_acked == 0);
    CHECK(sender.unacked_count() == 10);

    pf::net::InputPacket parsed;
    CHECK(pf::net::parse_input_packet(pkt, last_sz, parsed));
    CHECK(parsed.events.front().sequence == 0xFFFFFFFCu);
    CHECK(parsed.events.back().sequence == 5u);

    std::vector<pf_input_event> delivered;
    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
    CHECK(delivered.size() == 10);
    CHECK(receiver.last_delivered_sequence() == 5u);

    // 迟到旧包（比如只含 0xFFFFFFFD）必须被去重。
    pf::net::InputPacket old_pkt;
    old_pkt.client_id = 6006;
    pf_input_event old_ev = make_key(5, true);
    old_ev.sequence = 0xFFFFFFFDu;
    old_pkt.events.push_back(old_ev);
    CHECK(receiver.accept(old_pkt, [&](const pf_input_event &ev) { delivered.push_back(ev); }) == 0);
    CHECK(delivered.size() == 10);

    CHECK(sender.on_ack(5u, 30000, nullptr).newly_acked == 10);
    CHECK(!sender.has_unacked());
}

// 8. 双向 AES-256-GCM + 50% 输入丢包 + 30% ACK 丢包 + 20% 密文重复 + 乱序随机压测。
void test_encrypted_lossy_network_simulation()
{
    std::array<uint8_t, 32> key_c2h{};
    std::array<uint8_t, 32> key_h2c{};
    for (size_t i = 0; i < 32; ++i) {
        key_c2h[i] = static_cast<uint8_t>(0x30 + i);
        key_h2c[i] = static_cast<uint8_t>(0xA0 + i);
    }

    pf::net::MediaEncryptor client_tx;
    pf::net::MediaDecryptor host_rx;
    pf::net::MediaEncryptor host_tx;
    pf::net::MediaDecryptor client_rx;
    CHECK(client_tx.reset(key_c2h));
    CHECK(host_rx.reset(key_c2h));
    CHECK(host_tx.reset(key_h2c));
    CHECK(client_rx.reset(key_h2c));

    pf::net::InputSender sender;
    pf::net::InputReceiver receiver;
    sender.reset(7007);

    struct InFlight {
        int64_t deliver_us = 0;
        std::vector<uint8_t> cipher;
    };
    std::vector<InFlight> c2h_flight;
    std::vector<InFlight> h2c_flight;
    std::mt19937 rng(20261203u);
    std::uniform_int_distribution<int> pct(0, 99);
    std::uniform_int_distribution<int> lat(2000, 28000);

    auto send_c2h = [&](const uint8_t *plain, size_t size, int64_t now) {
        uint8_t cipher[pf::net::kMaxDatagram];
        size_t csz = 0;
        CHECK(client_tx.encrypt(plain, size, cipher, sizeof(cipher), csz));
        if (pct(rng) < 50) {
            return; // 50% 丢包
        }
        c2h_flight.push_back({now + lat(rng), std::vector<uint8_t>(cipher, cipher + csz)});
        if (pct(rng) < 20) {
            // 20% 密文重复（应由 MediaDecryptor 防重放静默丢弃）
            c2h_flight.push_back({now + lat(rng) + 5000, std::vector<uint8_t>(cipher, cipher + csz)});
        }
    };

    auto send_h2c = [&](const uint8_t *plain, size_t size, int64_t now) {
        uint8_t cipher[pf::net::kMaxDatagram];
        size_t csz = 0;
        CHECK(host_tx.encrypt(plain, size, cipher, sizeof(cipher), csz));
        if (pct(rng) < 30) {
            return; // 30% ACK 丢包
        }
        h2c_flight.push_back({now + lat(rng), std::vector<uint8_t>(cipher, cipher + csz)});
    };

    constexpr uint32_t kEvents = 200;
    std::vector<pf_input_event> expected;
    std::vector<pf_input_event> delivered;
    uint32_t next_emit = 0;
    int64_t now = 0;

    for (; now < 8000000; now += 2000) {
        // 每 10 ms 发 1 条离散键鼠事件。
        if (next_emit < kEvents && (now % 10000) == 0) {
            pf_input_event ev{};
            switch (next_emit % 3) {
            case 0:
                ev = make_key(4 + (next_emit % 26), (next_emit % 2) == 0);
                break;
            case 1:
                ev = make_button(PF_MOUSE_BUTTON_LEFT, (next_emit % 2) == 0);
                break;
            default:
                ev = make_wheel(0.0f, (next_emit % 2) == 0 ? 1.0f : -1.0f);
                break;
            }
            expected.push_back(ev);
            uint8_t pkt[pf::net::kMaxInputPacketSize];
            const size_t sz = sender.enqueue(ev, now, pkt);
            CHECK(sz > 0);
            send_c2h(pkt, sz, now);
            ++next_emit;
        }

        // 定时补发检查。
        {
            uint8_t retry[pf::net::kMaxInputPacketSize];
            const size_t rsz = sender.poll_retransmit(now, 20000, retry);
            if (rsz > 0) {
                send_c2h(retry, rsz, now);
            }
        }

        // 投递到点的 c2h 包。
        for (auto it = c2h_flight.begin(); it != c2h_flight.end();) {
            if (it->deliver_us <= now) {
                uint8_t plain[pf::net::kMaxDatagram];
                size_t psz = 0;
                const auto st = host_rx.decrypt(it->cipher.data(), it->cipher.size(), plain, sizeof(plain), psz);
                CHECK(st == pf::net::MediaDecryptStatus::ok || st == pf::net::MediaDecryptStatus::replayed);
                if (st == pf::net::MediaDecryptStatus::ok) {
                    pf::net::InputPacket parsed;
                    CHECK(pf::net::parse_input_packet(plain, psz, parsed));
                    receiver.accept(parsed, [&](const pf_input_event &ev) { delivered.push_back(ev); });
                    if (receiver.has_delivered()) {
                        uint8_t ack_buf[pf::net::kInputAckSize];
                        pf::net::write_input_ack({parsed.client_id, receiver.last_delivered_sequence()}, ack_buf);
                        send_h2c(ack_buf, sizeof(ack_buf), now);
                    }
                }
                it = c2h_flight.erase(it);
            } else {
                ++it;
            }
        }

        // 投递到点的 h2c ACK 包。
        for (auto it = h2c_flight.begin(); it != h2c_flight.end();) {
            if (it->deliver_us <= now) {
                uint8_t plain[pf::net::kMaxDatagram];
                size_t psz = 0;
                const auto st = client_rx.decrypt(it->cipher.data(), it->cipher.size(), plain, sizeof(plain), psz);
                CHECK(st == pf::net::MediaDecryptStatus::ok || st == pf::net::MediaDecryptStatus::replayed);
                if (st == pf::net::MediaDecryptStatus::ok) {
                    pf::net::InputAck ack;
                    CHECK(pf::net::parse_input_ack(plain, psz, ack));
                    uint8_t next_pkt[pf::net::kMaxInputPacketSize];
                    const auto res = sender.on_ack(ack.ack_sequence, now, next_pkt);
                    if (res.next_packet_size > 0) {
                        send_c2h(next_pkt, res.next_packet_size, now);
                    }
                }
                it = h2c_flight.erase(it);
            } else {
                ++it;
            }
        }

        if (next_emit == kEvents && !sender.has_unacked() && c2h_flight.empty() && h2c_flight.empty()) {
            break;
        }
    }

    CHECK(!sender.has_unacked());
    CHECK(delivered.size() == kEvents);
    for (uint32_t i = 0; i < kEvents; ++i) {
        CHECK(delivered[i].sequence == i + 1);
        CHECK(same_payload(delivered[i], expected[i]));
    }
}

#if defined(_WIN32)
// 9. 真实双端 UDP + QUIC + SPAKE2 + AES-256-GCM 端到端输入验证（无硬件编解码器时温和跳过此项）。
void test_live_host_session_input_e2e()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
                                 ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        std::puts("  live e2e skipped (no D3D11 hardware video device)");
        return;
    }

    struct Capture {
        std::mutex mu;
        std::vector<pf_input_event> events;
    } cap;

    struct TempDirGuard {
        std::filesystem::path path;
        ~TempDirGuard()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } temp_dir{std::filesystem::temp_directory_path() / "playfast_input_e2e_test"};
    const std::string data_dir = temp_dir.path.string();

    struct HostDeleter {
        void operator()(pf_host *h) const { pf_host_destroy(h); }
    };
    struct SessionDeleter {
        void operator()(pf_session *s) const { pf_session_destroy(s); }
    };

    pf_host_config hcfg{};
    hcfg.bind_address = "127.0.0.1";
    hcfg.allow_address = "127.0.0.1";
    hcfg.port = 36895;
    hcfg.data_dir = data_dir.c_str();
    hcfg.device_id = "654321098";
    hcfg.access_code = "InPt7890";
    hcfg.on_input = [](const pf_input_event *ev, void *user) {
        auto *c = static_cast<Capture *>(user);
        const std::lock_guard<std::mutex> lock(c->mu);
        c->events.push_back(*ev);
    };
    hcfg.on_input_user = &cap;

    pf_host *raw_host = nullptr;
    const pf_result hr = pf_host_create(&hcfg, &raw_host);
    if (hr == PF_ERR_UNSUPPORTED || hr == PF_ERR_NOT_FOUND) {
        std::puts("  live e2e skipped (no hardware encoder or capture output on this host)");
        return;
    }
    CHECK(hr == PF_OK && raw_host != nullptr);
    const std::unique_ptr<pf_host, HostDeleter> host(raw_host);

    pf_host_status hst{};
    CHECK(pf_host_get_status(host.get(), &hst) == PF_OK);

    const std::string host_addr = "127.0.0.1:" + std::to_string(hst.port);
    pf_session_config scfg{};
    scfg.host = host_addr.c_str();
    scfg.d3d11_device = device.Get();
    scfg.device_id = hst.device_id;
    scfg.access_code = hst.access_code;
    scfg.cert_fingerprint = hst.cert_fingerprint;

    pf_session *raw_session = nullptr;
    const pf_result sr = pf_session_create(&scfg, &raw_session);
    if (sr == PF_ERR_UNSUPPORTED) {
        std::puts("  live e2e skipped (no hardware decoder on this host)");
        return;
    }
    CHECK(sr == PF_OK && raw_session != nullptr);
    const std::unique_ptr<pf_session, SessionDeleter> session(raw_session);

    // 等认证与双向媒体通道连通。
    const int64_t deadline = pf_clock_now_us() + 4000000;
    pf_session_stats sst{};
    while (pf_clock_now_us() < deadline) {
        pf_frame frame{};
        const pf_result ar = pf_session_acquire_frame(session.get(), 10, &frame);
        CHECK(ar >= 0);
        CHECK(pf_session_get_stats(session.get(), &sst) == PF_OK);
        if (sst.connected != 0) {
            break;
        }
    }
    CHECK(sst.connected != 0);

    // 非法参数必须在会话层被拒绝。
    CHECK(pf_session_send_pointer_motion(session.get(), std::numeric_limits<float>::quiet_NaN(), 0.0f)
          == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_relative(session.get(), std::numeric_limits<float>::quiet_NaN(), 0.0f)
          == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_button(session.get(), static_cast<pf_mouse_button>(0), 1u)
          == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_button(session.get(), static_cast<pf_mouse_button>(6), 1u)
          == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_pointer_wheel(session.get(), std::numeric_limits<float>::infinity(), 0.0f)
          == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_key(session.get(), 0u, 1u, 0u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_key(session.get(), 0x10000u, 1u, 0u) == PF_ERR_INVALID_ARGUMENT);
    CHECK(pf_session_send_key(session.get(), 4u, 1u, 0x2u) == PF_ERR_INVALID_ARGUMENT);

    // 发送一整组混合键鼠事件，走真实 UDP + AES-256-GCM 端到端往返。
    const std::vector<pf_input_event> expected = {
        make_motion(123.5f, 456.25f),
        make_relative(-42.0f, 18.5f),
        make_button(PF_MOUSE_BUTTON_LEFT, true),
        make_motion(140.0f, 460.0f),
        make_button(PF_MOUSE_BUTTON_LEFT, false),
        make_wheel(0.5f, -2.0f),
        make_key(4u /* A */, true, 0u),
        make_key(4u /* A */, true, PF_KEY_FLAG_REPEAT),
        make_key(4u /* A */, false, 0u),
        make_button(PF_MOUSE_BUTTON_X2, true),
        make_button(PF_MOUSE_BUTTON_X2, false),
    };

    for (const pf_input_event &ev : expected) {
        pf_result r = PF_OK;
        switch (ev.type) {
        case PF_INPUT_POINTER_MOTION:
            r = pf_session_send_pointer_motion(session.get(), ev.x, ev.y);
            break;
        case PF_INPUT_POINTER_RELATIVE:
            r = pf_session_send_pointer_relative(session.get(), ev.x, ev.y);
            break;
        case PF_INPUT_POINTER_BUTTON:
            r = pf_session_send_pointer_button(session.get(), static_cast<pf_mouse_button>(ev.code), ev.pressed);
            break;
        case PF_INPUT_POINTER_WHEEL:
            r = pf_session_send_pointer_wheel(session.get(), ev.x, ev.y);
            break;
        case PF_INPUT_KEY:
            r = pf_session_send_key(session.get(), ev.code, ev.pressed, ev.flags);
            break;
        }
        CHECK(r == PF_OK);
    }

    // 等待全部事件被被控端交付且被控制端收到 ACK。
    const int64_t wait_until = pf_clock_now_us() + 2000000;
    while (pf_clock_now_us() < wait_until) {
        CHECK(pf_session_get_stats(session.get(), &sst) == PF_OK);
        CHECK(pf_host_get_status(host.get(), &hst) == PF_OK);
        if (sst.input_events_acked == expected.size() && hst.input_events_received == expected.size()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    CHECK(sst.input_events_sent == expected.size());
    CHECK(sst.input_events_acked == expected.size());
    CHECK(sst.input_packets_sent >= 1);
    CHECK(sst.datagrams_invalid == 0);
    CHECK(hst.input_events_received == expected.size());
    CHECK(hst.input_packets_received >= 1);

    {
        const std::lock_guard<std::mutex> lock(cap.mu);
        CHECK(cap.events.size() == expected.size());
        for (size_t i = 0; i < expected.size(); ++i) {
            CHECK(cap.events[i].sequence == i + 1);
            CHECK(same_payload(cap.events[i], expected[i]));
        }
    }

    std::puts("  live encrypted UDP host<->session input e2e passed (10/10 events verified)");
}

// 10. Windows SendInput 键码映射与多显示器/DPI 虚拟桌面坐标映射单元测试（纯逻辑，不触发真实 SendInput）。
void test_win_input_injector_mapping()
{
    pf::win::WinKeyMapping km{};

    // 常见按键、扩展键、修饰键、Pause 回退与非法码检查。
    CHECK(pf::win::map_hid_to_windows_key(0x04u, km) && km.scan_code == 0x1Eu && !km.extended && km.vk == 0); // A
    CHECK(pf::win::map_hid_to_windows_key(0x1Du, km) && km.scan_code == 0x2Cu && !km.extended);               // Z
    CHECK(pf::win::map_hid_to_windows_key(0x28u, km) && km.scan_code == 0x1Cu && !km.extended);               // Enter
    CHECK(pf::win::map_hid_to_windows_key(0x58u, km) && km.scan_code == 0x1Cu && km.extended);                // KP Enter
    CHECK(pf::win::map_hid_to_windows_key(0x4Cu, km) && km.scan_code == 0x53u && km.extended);                // Delete
    CHECK(pf::win::map_hid_to_windows_key(0x52u, km) && km.scan_code == 0x48u && km.extended);                // Up
    CHECK(pf::win::map_hid_to_windows_key(0xE0u, km) && km.scan_code == 0x1Du && !km.extended);               // LCtrl
    CHECK(pf::win::map_hid_to_windows_key(0xE4u, km) && km.scan_code == 0x1Du && km.extended);                // RCtrl
    CHECK(pf::win::map_hid_to_windows_key(0xE3u, km) && km.scan_code == 0x5Bu && km.extended);                // LWin
    CHECK(pf::win::map_hid_to_windows_key(0x48u, km) && km.scan_code == 0 && km.vk == VK_PAUSE);              // Pause
    CHECK(!pf::win::map_hid_to_windows_key(0u, km));
    CHECK(!pf::win::map_hid_to_windows_key(0xFFFFu, km));

    // 单屏 1920x1080 标准映射。
    const RECT single_rect{0, 0, 1920, 1080};
    LONG ax = -1;
    LONG ay = -1;
    CHECK(pf::win::map_pointer_to_virtual_desktop(0.0f, 0.0f, 1920, 1080, single_rect, single_rect, ax, ay));
    CHECK(ax == 0 && ay == 0);
    CHECK(pf::win::map_pointer_to_virtual_desktop(1920.0f, 1080.0f, 1920, 1080, single_rect, single_rect, ax, ay));
    CHECK(ax == 65535 && ay == 65535);
    CHECK(pf::win::map_pointer_to_virtual_desktop(960.0f, 540.0f, 1920, 1080, single_rect, single_rect, ax, ay));
    CHECK(std::abs(ax - 32768) <= 2 && std::abs(ay - 32768) <= 2);

    // 125% DPI 虚拟化：采集画面 1920x1080，逻辑桌面 1536x864，比例映射应完全抵消缩放差异。
    const RECT dpi125_rect{0, 0, 1536, 864};
    CHECK(pf::win::map_pointer_to_virtual_desktop(1920.0f, 1080.0f, 1920, 1080, dpi125_rect, dpi125_rect, ax, ay));
    CHECK(ax == 65535 && ay == 65535);
    CHECK(pf::win::map_pointer_to_virtual_desktop(960.0f, 540.0f, 1920, 1080, dpi125_rect, dpi125_rect, ax, ay));
    CHECK(std::abs(ax - 32768) <= 2 && std::abs(ay - 32768) <= 2);

    // 上下双屏且副屏在负 Y 坐标：副屏 (0,-1080)-(1920,0)，主屏 (0,0)-(1920,1080)，虚拟桌面 (0,-1080)-(1920,1080)。
    const RECT top_display{0, -1080, 1920, 0};
    const RECT bottom_display{0, 0, 1920, 1080};
    const RECT dual_virt{0, -1080, 1920, 1080};

    // 副屏左上角 -> (0, 0)；副屏右下角 -> (65535, ~32752)。
    CHECK(pf::win::map_pointer_to_virtual_desktop(0.0f, 0.0f, 1920, 1080, top_display, dual_virt, ax, ay));
    CHECK(ax == 0 && ay == 0);
    CHECK(pf::win::map_pointer_to_virtual_desktop(1920.0f, 1080.0f, 1920, 1080, top_display, dual_virt, ax, ay));
    CHECK(ax == 65535 && std::abs(ay - 32752) <= 20);

    // 主屏左上角 -> (0, ~32783)；主屏右下角 -> (65535, 65535)。
    CHECK(pf::win::map_pointer_to_virtual_desktop(0.0f, 0.0f, 1920, 1080, bottom_display, dual_virt, ax, ay));
    CHECK(ax == 0 && std::abs(ay - 32783) <= 20);
    CHECK(pf::win::map_pointer_to_virtual_desktop(1920.0f, 1080.0f, 1920, 1080, bottom_display, dual_virt, ax, ay));
    CHECK(ax == 65535 && ay == 65535);

    // 非法几何或 NaN 坐标必须拒绝。
    CHECK(!pf::win::map_pointer_to_virtual_desktop(std::numeric_limits<float>::quiet_NaN(), 0.0f, 1920, 1080,
                                                   single_rect, single_rect, ax, ay));
    CHECK(!pf::win::map_pointer_to_virtual_desktop(0.0f, 0.0f, 0, 1080, single_rect, single_rect, ax, ay));
    const RECT empty_rect{0, 0, 0, 0};
    CHECK(!pf::win::map_pointer_to_virtual_desktop(0.0f, 0.0f, 1920, 1080, empty_rect, single_rect, ax, ay));
}
#endif

} // namespace

int main()
{
    test_wire_format_and_validation();
    test_loss_recovery_without_retransmit_wait();
    test_reorder_and_duplicate();
    test_tail_retransmit_prevents_stuck_key();
    test_high_rate_motion_protects_discrete_events();
    test_relative_motion_lossless_coalescing();
    test_discrete_burst_relay_on_ack();
    test_sequence_wraparound_and_bogus_ack();
    test_encrypted_lossy_network_simulation();
#if defined(_WIN32)
    test_win_input_injector_mapping();
    test_live_host_session_input_e2e();
#endif

    if (failures != 0) {
        std::fprintf(stderr, "input_channel_test: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("input channel tests passed");
    return 0;
}
