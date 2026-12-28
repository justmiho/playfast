// M2 第 6 步单元测试：
//   - 媒体面 AES-256-GCM 认证加密（首字节 0xA0 满足 RFC 9443、不与 QUIC 重叠、单调 packet_number、方向隔离）
//   - AAD / 密文 / Tag / 格式篡改检测，验签失败清零输出防明文泄露
//   - 2048 包滑动窗口防重放（精确边界 diff=2047/2048、4096-bit 位图无边缘碰撞、重复包返回 replayed、
//     伪造超大包号不污染窗口、大跨度合法跳跃）
//   - packet_number 达到 UINT64_MAX 耗尽拒发（绝不回绕复用 nonce）
//   - 与 media_packet / FEC / QUIC 控制面真实导出密钥的端到端集成（全密文严格 <= 1200 字节）

#include "playfast/core.h"

#include "net/control_protocol.h"
#include "net/identity.h"
#include "net/media_crypto.h"
#include "net/media_packet.h"
#include "net/quic_control.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
            ++g_failures;                                                                                              \
        }                                                                                                              \
    } while (0)

std::array<uint8_t, 32> make_key(uint8_t seed)
{
    std::array<uint8_t, 32> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(seed ^ (i * 13u + 7u));
    }
    return key;
}

void test_basic_roundtrip_and_rfc9443()
{
    pf::net::MediaEncryptor enc;
    pf::net::MediaDecryptor dec;

    // 未装载密钥前必须拒绝加解密。
    const uint8_t sample[] = {0x80, 0x01, 0x02, 0x03, 0x04};
    uint8_t cipher[pf::net::kMaxDatagram] = {};
    uint8_t plain[pf::net::kMaxDatagram] = {};
    size_t cipher_size = 99;
    size_t plain_size = 99;
    CHECK(!enc.active());
    CHECK(!dec.active());
    CHECK(!enc.encrypt(sample, sizeof(sample), cipher, sizeof(cipher), cipher_size));
    CHECK(cipher_size == 0);
    CHECK(dec.decrypt(sample, sizeof(sample), plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::invalid);

    const auto key_a = make_key(0x31);
    const auto key_b = make_key(0x97);
    CHECK(enc.reset(key_a));
    CHECK(dec.reset(key_a));
    CHECK(enc.active());
    CHECK(dec.active());
    CHECK(enc.next_packet_number() == 1);

    // 相同明文加密两次：包号单调递增，外层密文与 Tag 完全不同，且均满足 RFC 9443 媒体区间、非 QUIC。
    uint8_t cipher1[pf::net::kMaxDatagram] = {};
    uint8_t cipher2[pf::net::kMaxDatagram] = {};
    size_t c1_size = 0;
    size_t c2_size = 0;
    CHECK(enc.encrypt(sample, sizeof(sample), cipher1, sizeof(cipher1), c1_size));
    CHECK(enc.encrypt(sample, sizeof(sample), cipher2, sizeof(cipher2), c2_size));
    CHECK(c1_size == sizeof(sample) + pf::net::kMediaCipherOverhead);
    CHECK(c2_size == c1_size);
    CHECK(enc.next_packet_number() == 3);
    CHECK(cipher1[0] == pf::net::kMediaCipherHeader);
    CHECK(cipher1[0] >= 128 && cipher1[0] <= 191);
    CHECK(!pf::net::is_quic_packet(cipher1, c1_size));
    CHECK(std::memcmp(cipher1, cipher2, c1_size) != 0);
    CHECK(std::memcmp(cipher1 + pf::net::kMediaCipherHeaderSize, cipher2 + pf::net::kMediaCipherHeaderSize,
                      sizeof(sample))
          != 0);

    CHECK(dec.decrypt(cipher1, c1_size, plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::ok);
    CHECK(plain_size == sizeof(sample));
    CHECK(std::memcmp(plain, sample, sizeof(sample)) == 0);
    CHECK(dec.highest_packet_number() == 1);

    CHECK(dec.decrypt(cipher2, c2_size, plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::ok);
    CHECK(plain_size == sizeof(sample));
    CHECK(std::memcmp(plain, sample, sizeof(sample)) == 0);
    CHECK(dec.highest_packet_number() == 2);

    // 另一方向密钥绝不能解开。
    pf::net::MediaDecryptor wrong_dec;
    CHECK(wrong_dec.reset(key_b));
    std::memset(plain, 0xCC, sizeof(plain));
    CHECK(wrong_dec.decrypt(cipher1, c1_size, plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::auth_failed);
    CHECK(plain_size == 0);
    for (size_t i = 0; i < sizeof(sample); ++i) {
        CHECK(plain[i] == 0);
    }

    // clear() 之后必须停用。
    enc.clear();
    dec.clear();
    CHECK(!enc.active());
    CHECK(!dec.active());
    CHECK(!enc.encrypt(sample, sizeof(sample), cipher1, sizeof(cipher1), c1_size));
    CHECK(dec.decrypt(cipher2, c2_size, plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::invalid);
}

void test_tamper_and_invalid_inputs()
{
    const auto key = make_key(0x5A);
    pf::net::MediaEncryptor enc;
    pf::net::MediaDecryptor dec;
    CHECK(enc.reset(key));
    CHECK(dec.reset(key));

    std::vector<uint8_t> message(256);
    for (size_t i = 0; i < message.size(); ++i) {
        message[i] = static_cast<uint8_t>(0x80u ^ (i * 5u));
    }
    uint8_t cipher[pf::net::kMaxDatagram] = {};
    size_t cipher_size = 0;
    CHECK(enc.encrypt(message.data(), message.size(), cipher, sizeof(cipher), cipher_size));

    uint8_t plain[pf::net::kMaxDatagram] = {};
    size_t plain_size = 0;

    // 1. 篡改外层 marker 字节 -> invalid
    {
        std::vector<uint8_t> bad(cipher, cipher + cipher_size);
        bad[0] ^= 0x01;
        CHECK(dec.decrypt(bad.data(), bad.size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::invalid);
    }
    // 2. 篡改 packet_number（AAD）-> auth_failed 且清零输出
    {
        std::vector<uint8_t> bad(cipher, cipher + cipher_size);
        bad[8] ^= 0x02;
        std::memset(plain, 0xAA, message.size());
        CHECK(dec.decrypt(bad.data(), bad.size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::auth_failed);
        CHECK(plain_size == 0);
        for (size_t i = 0; i < message.size(); ++i) {
            CHECK(plain[i] == 0);
        }
    }
    // 3. 篡改密文字节 -> auth_failed 且清零输出
    {
        std::vector<uint8_t> bad(cipher, cipher + cipher_size);
        bad[pf::net::kMediaCipherHeaderSize + 17] ^= 0x80;
        std::memset(plain, 0x55, message.size());
        CHECK(dec.decrypt(bad.data(), bad.size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::auth_failed);
        CHECK(plain_size == 0);
        for (size_t i = 0; i < message.size(); ++i) {
            CHECK(plain[i] == 0);
        }
    }
    // 4. 篡改 GCM Tag 字节 -> auth_failed 且清零输出
    {
        std::vector<uint8_t> bad(cipher, cipher + cipher_size);
        bad[bad.size() - 1] ^= 0x01;
        std::memset(plain, 0x77, message.size());
        CHECK(dec.decrypt(bad.data(), bad.size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::auth_failed);
        CHECK(plain_size == 0);
        for (size_t i = 0; i < message.size(); ++i) {
            CHECK(plain[i] == 0);
        }
    }
    // 5. 截断长度（<= 开销）、包号为 0、输出缓冲不够 -> invalid
    {
        CHECK(dec.decrypt(cipher, pf::net::kMediaCipherOverhead, plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::invalid);
        std::vector<uint8_t> zero_pn(cipher, cipher + cipher_size);
        std::memset(zero_pn.data() + 1, 0, 8);
        CHECK(dec.decrypt(zero_pn.data(), zero_pn.size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::invalid);
        CHECK(dec.decrypt(cipher, cipher_size, plain, message.size() - 1, plain_size)
              == pf::net::MediaDecryptStatus::invalid);
    }

    // 所有非法/篡改包都不能污染防重放窗口，原始合法包此时依然可以解开。
    CHECK(dec.highest_packet_number() == 0);
    CHECK(dec.decrypt(cipher, cipher_size, plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::ok);
    CHECK(plain_size == message.size());
    CHECK(std::memcmp(plain, message.data(), message.size()) == 0);
}

void test_replay_window_and_dos_resistance()
{
    const auto key = make_key(0xA3);
    pf::net::MediaEncryptor enc;
    pf::net::MediaDecryptor dec;
    CHECK(enc.reset(key));
    CHECK(dec.reset(key));

    auto make_packet_at = [&](uint64_t pn) -> std::vector<uint8_t> {
        CHECK(enc.advance_packet_number(pn));
        uint8_t pt[16] = {};
        pt[0] = 0x80;
        std::memcpy(pt + 1, &pn, sizeof(pn));
        std::vector<uint8_t> ct(sizeof(pt) + pf::net::kMediaCipherOverhead);
        size_t out_size = 0;
        CHECK(enc.encrypt(pt, sizeof(pt), ct.data(), ct.size(), out_size));
        ct.resize(out_size);
        return ct;
    };

    uint8_t plain[64] = {};
    size_t plain_size = 0;

    // 1. 乱序到达 + 重复包返回 replayed
    std::vector<std::vector<uint8_t>> pkts;
    for (uint64_t pn = 1; pn <= 12; ++pn) {
        pkts.push_back(make_packet_at(pn));
    }
    const size_t order[] = {9, 4, 0, 11, 2, 7, 1, 10, 5, 3, 8, 6};
    for (size_t idx : order) {
        CHECK(dec.decrypt(pkts[idx].data(), pkts[idx].size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::ok);
        // 立刻重放同一密文（模拟 NetSim dup 或网络重放攻击）-> replayed
        CHECK(dec.decrypt(pkts[idx].data(), pkts[idx].size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::replayed);
    }
    CHECK(dec.highest_packet_number() == 12);

    // 2. 伪造超大包号（1000000）的垃圾包不得推进防重放窗口
    std::vector<uint8_t> forged = pkts[0];
    const uint64_t huge_pn = 1'000'000ull;
    for (int i = 0; i < 8; ++i) {
        forged[1 + i] = static_cast<uint8_t>(huge_pn >> ((7 - i) * 8));
    }
    CHECK(dec.decrypt(forged.data(), forged.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::auth_failed);
    CHECK(dec.highest_packet_number() == 12);

    // 合法包 pn = 13 仍正常通过
    const auto p13 = make_packet_at(13);
    CHECK(dec.decrypt(p13.data(), p13.size(), plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::ok);

    // 3. 精确窗口边界（kMediaReplayWindow = 2048）与 4096-bit 位图边缘无碰撞验证
    //    先在 pn = 2952 (差 2048，窗外) 与 pn = 2953 (差 2047，窗内最老) 之前准备包，
    //    同时在 pn = 2954 放一个已接收包、检查跳跃到 pn = 5000 后不会发生 64-bit word 边缘误清除。
    const auto p_too_old = make_packet_at(5000 - pf::net::kMediaReplayWindow);     // 2952
    const auto p_edge_in = make_packet_at(5000 - pf::net::kMediaReplayWindow + 1); // 2953
    const auto p_seen_before_jump = make_packet_at(2954);
    const auto p_mid = make_packet_at(4000);
    const auto p_high = make_packet_at(5000);

    CHECK(dec.decrypt(p_seen_before_jump.data(), p_seen_before_jump.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.decrypt(p_high.data(), p_high.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.highest_packet_number() == 5000);

    // 2954 仍在窗口内且之前已收过 -> 必须记住已收过，返回 replayed（若用 2048-bit 环形位图这里会与新边缘 word 碰撞！）
    CHECK(dec.decrypt(p_seen_before_jump.data(), p_seen_before_jump.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::replayed);
    // 2952 刚好滑出窗口 -> replayed
    CHECK(dec.decrypt(p_too_old.data(), p_too_old.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::replayed);
    // 2953 刚好在窗口内最老边界 -> 首次 ok，二次 replayed
    CHECK(dec.decrypt(p_edge_in.data(), p_edge_in.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.decrypt(p_edge_in.data(), p_edge_in.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::replayed);
    // 4000 窗内未见过 -> ok
    CHECK(dec.decrypt(p_mid.data(), p_mid.size(), plain, sizeof(plain), plain_size) == pf::net::MediaDecryptStatus::ok);

    // 4. 大跨度合法跳跃（超过整个 4096-bit 位图宽度）：旧包全部拒绝，新窗口正常接收乱序
    const auto p_jump_prev = make_packet_at(20000);
    const auto p_jump_high = make_packet_at(20050);
    CHECK(dec.decrypt(p_jump_high.data(), p_jump_high.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.highest_packet_number() == 20050);
    CHECK(dec.decrypt(p_jump_prev.data(), p_jump_prev.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.decrypt(p_jump_prev.data(), p_jump_prev.size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::replayed);
}

void test_packet_number_exhaustion()
{
    const auto key = make_key(0x7E);
    pf::net::MediaEncryptor enc;
    pf::net::MediaDecryptor dec;
    CHECK(enc.reset(key));
    CHECK(dec.reset(key));

    CHECK(!enc.advance_packet_number(0));
    CHECK(enc.advance_packet_number(UINT64_MAX - 1));
    CHECK(!enc.advance_packet_number(UINT64_MAX - 2)); // 绝不允许回退

    const uint8_t pt[] = {0x81, 0x11, 0x22};
    uint8_t ct1[64] = {};
    uint8_t ct2[64] = {};
    uint8_t ct3[64] = {};
    uint8_t out[64] = {};
    size_t ct1_size = 0;
    size_t ct2_size = 0;
    size_t ct3_size = 0;
    size_t out_size = 0;

    CHECK(enc.encrypt(pt, sizeof(pt), ct1, sizeof(ct1), ct1_size)); // pn = UINT64_MAX - 1
    CHECK(enc.encrypt(pt, sizeof(pt), ct2, sizeof(ct2), ct2_size)); // pn = UINT64_MAX
    // 耗尽后必须拒发，绝不回绕复用 nonce
    CHECK(!enc.encrypt(pt, sizeof(pt), ct3, sizeof(ct3), ct3_size));
    CHECK(ct3_size == 0);

    CHECK(dec.decrypt(ct1, ct1_size, out, sizeof(out), out_size) == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.decrypt(ct2, ct2_size, out, sizeof(out), out_size) == pf::net::MediaDecryptStatus::ok);
    CHECK(dec.highest_packet_number() == UINT64_MAX);
}

struct WirePacket {
    pf::net::Endpoint from;
    pf::net::Endpoint to;
    std::vector<uint8_t> data;
};

pf::net::Endpoint make_ep(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port_host)
{
    pf::net::Endpoint ep;
    ep.addr = static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) | (static_cast<uint32_t>(c) << 16)
        | (static_cast<uint32_t>(d) << 24);
    ep.port = static_cast<uint16_t>((port_host >> 8) | (port_host << 8));
    return ep;
}

void test_quic_exported_keys_and_media_packet_integration()
{
    pf::net::HostIdentity identity;
    std::string error;
    CHECK(pf::net::generate_ephemeral_identity(identity, error));

    const pf::net::Endpoint host_ep = make_ep(127, 0, 0, 1, 36880);
    const pf::net::Endpoint client_ep = make_ep(127, 0, 0, 1, 51234);

    pf::net::AuthenticatedPeer host_peer{};
    bool host_authed = false;

    pf::net::QuicControlHost host;
    pf::net::QuicHostConfig hcfg;
    hcfg.local = host_ep;
    hcfg.identity = identity;
    hcfg.host_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    hcfg.default_bitrate_kbps = 20000;
    pf::net::QuicHostCallbacks hcbs;
    hcbs.on_authenticated = [&](const pf::net::AuthenticatedPeer &peer) {
        host_peer = peer;
        host_authed = true;
    };
    CHECK(host.start(hcfg, std::move(hcbs), error));

    std::deque<WirePacket> bus;
    uint64_t now_ns = 1'000'000'000ull;
    auto push_pkt = [&](const pf::net::Endpoint &from, const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
        CHECK(pf::net::is_quic_packet(d, n));
        bus.push_back({from, to, std::vector<uint8_t>(d, d + n)});
    };

    pf::net::QuicControlClient client;
    pf::net::QuicClientConfig ccfg;
    ccfg.local = client_ep;
    ccfg.remote = host_ep;
    ccfg.access_code = identity.access_code;
    ccfg.expected_device_id = identity.device_id;
    ccfg.expected_cert_fingerprint = identity.cert_fingerprint;
    ccfg.client_codec_mask = pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
    ccfg.media_client_id = 0x12345678u;
    CHECK(client.start(ccfg, now_ns,
                       [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { push_pkt(client_ep, to, d, n); },
                       error));

    for (int step = 0; step < 200 && !(host_authed && client.state() == pf::net::QuicControlClient::State::authenticated);
         ++step) {
        if (!bus.empty()) {
            WirePacket pkt = std::move(bus.front());
            bus.pop_front();
            now_ns += 500'000ull;
            if (pkt.to == host_ep) {
                host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), now_ns,
                               [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                                   push_pkt(host_ep, to, d, n);
                               });
            } else {
                client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), now_ns,
                                 [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                                     push_pkt(client_ep, to, d, n);
                                 });
            }
        } else {
            now_ns += 2'000'000ull;
            host.tick(now_ns,
                      [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { push_pkt(host_ep, to, d, n); });
            client.tick(now_ns, [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                push_pkt(client_ep, to, d, n);
            });
        }
    }

    CHECK(host_authed);
    CHECK(client.state() == pf::net::QuicControlClient::State::authenticated);

    const auto &hkeys = host_peer.media_keys;
    const auto &ckeys = client.session_info().media_keys;

    // Host -> Client 加密视频帧 + FEC（覆盖单帧多块 + 丢 1 个数据包由 FEC 恢复）
    pf::net::MediaEncryptor host_tx;
    pf::net::MediaDecryptor client_rx;
    pf::net::MediaEncryptor client_tx;
    pf::net::MediaDecryptor host_rx;
    CHECK(host_tx.reset(hkeys.host_to_client));
    CHECK(client_rx.reset(ckeys.host_to_client));
    CHECK(client_tx.reset(ckeys.client_to_host));
    CHECK(host_rx.reset(hkeys.client_to_host));

    // 验证最大数据包 + 加密开销严格 <= kMaxDatagram (1200)
    static_assert(pf::net::kAeadOverhead == pf::net::kMediaCipherOverhead);
    static_assert(pf::net::kVideoHeaderSize + pf::net::kMaxVideoPayload + pf::net::kMediaCipherOverhead
                  == pf::net::kMaxDatagram);

    std::vector<uint8_t> frame(20000);
    for (size_t i = 0; i < frame.size(); ++i) {
        frame[i] = static_cast<uint8_t>((i * 29u + 13u) & 0xFFu);
    }

    std::vector<std::vector<uint8_t>> encrypted_video;
    uint16_t seq = 0;
    const pf::net::PacketSink encrypt_sink = [&](uint8_t *data, size_t size) {
        pf::net::set_packet_sequence(data, seq++);
        std::vector<uint8_t> cipher(pf::net::kMaxDatagram);
        size_t cipher_size = 0;
        CHECK(host_tx.encrypt(data, size, cipher.data(), cipher.size(), cipher_size));
        CHECK(cipher_size <= pf::net::kMaxDatagram);
        CHECK(!pf::net::is_quic_packet(cipher.data(), cipher_size));
        cipher.resize(cipher_size);
        encrypted_video.push_back(std::move(cipher));
    };
    CHECK(pf::net::packetize_video(0, 0, frame.data(), frame.size(), encrypt_sink));
    const size_t fec_count = pf::net::packetize_fec(0, 0, frame.data(), frame.size(), 20, encrypt_sink);
    CHECK(fec_count >= 1);

    // 故意丢掉第 2 个数据包并重复第 0 个数据包，验证 FEC + 防重放 + 解密协同重组出完全一致的原帧
    pf::net::FrameAssembler assembler;
    uint8_t plain[pf::net::kMaxDatagram] = {};
    size_t plain_size = 0;
    for (size_t i = 0; i < encrypted_video.size(); ++i) {
        if (i == 2) {
            continue;
        }
        CHECK(client_rx.decrypt(encrypted_video[i].data(), encrypted_video[i].size(), plain, sizeof(plain), plain_size)
              == pf::net::MediaDecryptStatus::ok);
        pf::net::PacketType type{};
        CHECK(pf::net::classify(plain, plain_size, type));
        CHECK(type == pf::net::PacketType::video || type == pf::net::PacketType::video_fec);
        assembler.add(plain, plain_size, 1000);
    }
    CHECK(client_rx.decrypt(encrypted_video[0].data(), encrypted_video[0].size(), plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::replayed);

    pf::net::AssembledFrame out_frame;
    CHECK(assembler.poll(1000, out_frame));
    CHECK(out_frame.data == frame);
    CHECK(assembler.packets_recovered() == 1);

    // Client -> Host 加密最大 Nack 与 ClientReport
    pf::net::Nack big_nack;
    big_nack.client_id = 0x12345678u;
    big_nack.frame_index = 42;
    for (uint16_t i = 0; i < pf::net::kMaxNackPackets; ++i) {
        big_nack.packets.push_back(i);
    }
    uint8_t nack_buf[pf::net::kMaxNackSize] = {};
    const size_t nack_len = pf::net::write_nack(big_nack, nack_buf);
    uint8_t nack_cipher[pf::net::kMaxDatagram] = {};
    size_t nack_cipher_len = 0;
    CHECK(client_tx.encrypt(nack_buf, nack_len, nack_cipher, sizeof(nack_cipher), nack_cipher_len));
    CHECK(nack_cipher_len <= pf::net::kMaxDatagram);
    CHECK(host_rx.decrypt(nack_cipher, nack_cipher_len, plain, sizeof(plain), plain_size)
          == pf::net::MediaDecryptStatus::ok);
    pf::net::Nack parsed_nack;
    CHECK(pf::net::parse_nack(plain, plain_size, parsed_nack));
    CHECK(parsed_nack.client_id == big_nack.client_id);
    CHECK(parsed_nack.frame_index == big_nack.frame_index);
    CHECK(parsed_nack.packets == big_nack.packets);
}

} // namespace

int main()
{
    test_basic_roundtrip_and_rfc9443();
    test_tamper_and_invalid_inputs();
    test_replay_window_and_dos_resistance();
    test_packet_number_exhaustion();
    test_quic_exported_keys_and_media_packet_integration();

    if (g_failures != 0) {
        std::fprintf(stderr, "media_crypto_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("media_crypto_test: all checks passed\n");
    return 0;
}
