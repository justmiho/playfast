// M5 协议层、防探测密钥生命周期与信令/中继核心状态机单元测试（纯逻辑，零显卡依赖）。

#include "net/identity.h"
#include "net/media_packet.h"
#include "net/nat_traversal.h"
#include "net/quic_control.h"
#include "net/stun_client.h"
#include "net/wan_protocol.h"
#include "relay_worker.h"
#include "server_key.h"
#include "signaling_service.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>
#if defined(_WIN32)
#  include <process.h>
#else
#  include <unistd.h>
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
#  include <crtdbg.h>
#endif

using namespace pf::net;
using namespace pf::srv;

namespace {

std::filesystem::path make_unique_test_dir(const char *prefix)
{
#if defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    return std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(pid));
}

int g_failures = 0;

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

void test_rfc9443_demux_and_4b_relay_header()
{
    // 0x08..0x0E 绝不能被误判为 QUIC 或媒体包。
    for (uint8_t b = kWireRelayC2H; b <= kWireSignalFrame; ++b) {
        CHECK(is_wan_packet_byte(b));
        CHECK(!is_quic_packet(&b, 1));
        PacketType mt{};
        CHECK(!classify(&b, 1, mt));
    }
    CHECK(is_relay_data_byte(kWireRelayC2H));
    CHECK(is_relay_data_byte(kWireRelayH2C));
    CHECK(!is_relay_data_byte(kWireRelayBind));

    // 4 字节中继头：6-bit gen (1..63) + 18-bit index (0..262143) 完整往返。
    const uint32_t tok = make_slot_token24(63, 262143);
    CHECK(slot_token_gen(tok) == 63);
    CHECK(slot_token_index(tok) == 262143);

    uint8_t pkt[20] = {};
    write_relay_header(kWireRelayC2H, tok, pkt);
    pkt[4] = 0xA0; // 内层 AEAD 媒体包
    uint8_t dir = 0;
    uint32_t out_tok = 0;
    CHECK(read_relay_header(pkt, sizeof(pkt), dir, out_tok));
    CHECK(dir == kWireRelayC2H && out_tok == tok);

    // 只有 4 字节（空载荷）或 gen == 0 必须拒收。
    CHECK(!read_relay_header(pkt, 4, dir, out_tok));
    write_relay_header(kWireRelayH2C, make_slot_token24(0, 5), pkt);
    CHECK(!read_relay_header(pkt, sizeof(pkt), dir, out_tok));
}

void test_locator_and_server_key_lifecycle()
{
    std::string host;
    uint16_t port = 0;
    std::string key;
    std::string err;

    // 1. 独立地址 + 密钥（省略端口自动用默认 PF_DEFAULT_SERVER_PORT）
    const std::string generated = "pfk_AbCdEfGh12345678AbCdEfGh12345678";
    CHECK(parse_server_locator("1.2.3.4", generated, kDefaultServerPort, host, port, key, err));
    CHECK(host == "1.2.3.4" && port == kDefaultServerPort && key == generated);

    // 2. 自定义端口 + key@host:port 快捷格式
    CHECK(parse_server_locator(generated + "@relay.example.com:45000", "", kDefaultServerPort, host, port, key, err));
    CHECK(host == "relay.example.com" && port == 45000 && key == generated);
    CHECK(parse_server_locator("localhost", "old!key1", kDefaultServerPort, host, port, key, err));

    // 3. 缺失、截断、混入无效字符的密钥均应拒绝。
    for (const char *bad : {"", "pfk_AbCdEfGh", "pfk_AbCdEfGh12345678AbCdEfGh1234567!", "old key1", "old@key1"}) {
        CHECK(!parse_server_locator("1.2.3.4:36881", bad, kDefaultServerPort, host, port, key, err));
    }
    CHECK(!parse_server_locator("pfk_AbCdEfGh@relay.example.com", "", kDefaultServerPort, host, port, key, err));

    // 4. 脱敏展示不暴露短口令前缀。
    const std::string masked = mask_server_key("old!key1");
    CHECK(masked.find("old!") == std::string::npos);
    CHECK(masked.find("id=") != std::string::npos);

    // 5. server.key 生命周期：首次生成打印 -> 二次静默加载不变 -> --reset-key 重置并再次打印。
    const std::filesystem::path tmp_dir = make_unique_test_dir("pf_wan_proto_key_test");
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    LoadedServerKey k1{};
    CHECK(load_or_create_server_key(tmp_dir.string(), false, k1, err));
    CHECK(k1.newly_generated && !k1.was_reset);
    CHECK(k1.plaintext_key.size() == 36 && k1.plaintext_key.rfind("pfk_", 0) == 0);
    CHECK(parse_server_locator("localhost", k1.plaintext_key, kDefaultServerPort, host, port, key, err));

    LoadedServerKey k2{};
    CHECK(load_or_create_server_key(tmp_dir.string(), false, k2, err));
    CHECK(!k2.newly_generated && !k2.was_reset);
    CHECK(k2.plaintext_key == k1.plaintext_key);
    CHECK(k2.auth_keys.key_id_hex == k1.auth_keys.key_id_hex);

    LoadedServerKey k3{};
    CHECK(load_or_create_server_key(tmp_dir.string(), true, k3, err));
    CHECK(!k3.newly_generated && k3.was_reset);
    CHECK(k3.plaintext_key != k1.plaintext_key);
    CHECK(k3.auth_keys.key_id_hex != k1.auth_keys.key_id_hex);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_signaling_registration_timeout()
{
    CHECK(wire_to_endpoint({0x7F000001u, 36881u}).is_loopback());
    CHECK(wire_to_endpoint({0x7F010203u, 36881u}).is_loopback());
    CHECK(!wire_to_endpoint({0xC0A8017Fu, 36881u}).is_loopback());

    // Loopback sink receives the requests but never replies. Advance the agent's clock without sleeping.
    HostIdentity identity{};
    std::string err;
    UdpSocket sink, sender;
    CHECK(sink.open("127.0.0.1", 0, err));
    CHECK(sender.open("127.0.0.1", 0, err));
    CHECK(generate_ephemeral_identity(identity, err));
    HostSignalingAgent agent;
    CHECK(agent.init(to_string(sink.local_endpoint()), "test-key", sender.port(), identity, true, {}, err));
    int warnings = 0;
    pf_set_log_callback([](pf_log_level level, const char *message, void *user) {
        if (level == PF_LOG_WARNING && std::strstr(message, "signaling registration timed out")) {
            ++*static_cast<int *>(user);
        }
    }, &warnings);
    for (int i = 0; i <= 70; ++i) {
        agent.tick(500000ll * i, false, sender);
        CHECK(warnings == (i < 10 ? 0 : i < 70 ? 1 : 2));
    }
    pf_set_log_callback(nullptr, nullptr);
    CHECK(!agent.online());
}

void test_relay_bind_punch_and_slot_table()
{
    std::array<uint8_t, 16> c_key{}, h_key{}, nonce{};
    CHECK(random_bytes_csprng(c_key.data(), c_key.size()));
    CHECK(random_bytes_csprng(h_key.data(), h_key.size()));
    CHECK(random_bytes_csprng(nonce.data(), nonce.size()));

    // PunchProbe 验签与防篡改
    PunchPacket p{};
    p.is_ack = false;
    p.flags = kPunchFlagNominate;
    p.sequence = 7;
    p.sent_time_us = 987654321;
    uint8_t pbuf[kPunchPacketSize];
    write_punch_packet(p, nonce, pbuf);
    PunchPacket pout{};
    CHECK(parse_and_verify_punch_packet(pbuf, sizeof(pbuf), nonce, pout));
    CHECK(!pout.is_ack && pout.flags == kPunchFlagNominate && pout.sequence == 7 && pout.sent_time_us == 987654321);
    pbuf[15] ^= 0x01;
    CHECK(!parse_and_verify_punch_packet(pbuf, sizeof(pbuf), nonce, pout));

    // RelaySlotTable：未激活拒绝 -> 激活 -> 绑定 -> 4B 热路径转发 -> 伪造源 IP 丢弃 -> 限速丢弃 -> 超时回收。
    RelaySlotTable table(256, 10);
    const uint32_t tok = make_slot_token24(3, 42);
    SlotCommand cmd{};
    cmd.type = SlotCmdType::activate;
    cmd.slot_index = 42;
    cmd.gen6 = 3;
    cmd.max_session_kbps = 8000; // 1 MB/s
    cmd.client_bind_key = c_key;
    cmd.host_bind_key = h_key;
    table.apply_command(cmd, 1'000'000'000ull);

    const WireEndpoint ep_client{0x0A000002u, 50001u};
    const WireEndpoint ep_host{0x0A000003u, 36880u};
    const WireEndpoint ep_spoof{0x0A000099u, 12345u};

    uint8_t bind_pkt[kRelayBindSize];
    uint8_t reply[kRelayBindAckSize];
    size_t reply_len = 0;
    WireEndpoint dst{};

    // Client Bind
    RelayBindMsg bmsg{RelayRole::client, 1, tok, 100};
    write_relay_bind(bmsg, c_key, bind_pkt);
    CHECK(table.process_datagram(ep_client, bind_pkt, sizeof(bind_pkt), 1'000'100'000ull, dst, reply, reply_len)
          == RelayAction::reply_small);
    RelayBindAckMsg ack{};
    CHECK(parse_relay_bind_ack(reply, reply_len, ack) && ack.status == RelayBindStatus::ok && !ack.peer_bound
          && ack.max_relay_kbps == 8000);

    // 错密钥 Bind 静默丢弃
    bind_pkt[20] ^= 0xFF;
    CHECK(table.process_datagram(ep_spoof, bind_pkt, sizeof(bind_pkt), 1'000'200'000ull, dst, reply, reply_len)
          == RelayAction::drop);

    // Host Bind
    bmsg = {RelayRole::host, 1, tok, 100};
    write_relay_bind(bmsg, h_key, bind_pkt);
    CHECK(table.process_datagram(ep_host, bind_pkt, sizeof(bind_pkt), 1'000'300'000ull, dst, reply, reply_len)
          == RelayAction::reply_small);
    CHECK(parse_relay_bind_ack(reply, reply_len, ack) && ack.peer_bound);

    // 4B 双向热路径转发
    uint8_t data_c2h[1204] = {};
    write_relay_header(kWireRelayC2H, tok, data_c2h);
    data_c2h[4] = 0xA0;
    CHECK(table.process_datagram(ep_client, data_c2h, sizeof(data_c2h), 1'000'400'000ull, dst, reply, reply_len)
          == RelayAction::forward_inplace);
    CHECK(dst == ep_host);

    // 伪造源 IP 发送同 slot_token24 必须静默丢弃
    CHECK(table.process_datagram(ep_spoof, data_c2h, sizeof(data_c2h), 1'000'450'000ull, dst, reply, reply_len)
          == RelayAction::drop);

    // 反向 H2C 转发
    uint8_t data_h2c[1204] = {};
    write_relay_header(kWireRelayH2C, tok, data_h2c);
    data_h2c[4] = 0xA0;
    CHECK(table.process_datagram(ep_host, data_h2c, sizeof(data_h2c), 1'000'500'000ull, dst, reply, reply_len)
          == RelayAction::forward_inplace);
    CHECK(dst == ep_client);

    // 11 秒无流量超时清理
    table.sweep_expired(12'000'000'000ull, 256);
    CHECK(table.stats().slots_active == 0 && table.stats().slots_expired == 1);
}

void test_signaling_blackhole_ecdsa_and_collision_reassign()
{
    const std::filesystem::path tmp_dir = make_unique_test_dir("pf_wan_sig_test");
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    ServerAuthKeys good_keys{};
    ServerAuthKeys bad_keys{};
    CHECK(derive_server_auth_keys("pfk_GoodServerKey0000000000000001", good_keys));
    CHECK(derive_server_auth_keys("pfk_WrongScannerKey99999999999999", bad_keys));

    uint32_t next_slot = 1;
    auto alloc_fn = [&](RelayAllocation &out) -> bool {
        out.worker_index = 0;
        out.relay_port = 45000;
        out.slot_token24 = make_slot_token24(1, next_slot++);
        random_bytes_csprng(out.client_bind_key.data(), 16);
        random_bytes_csprng(out.host_bind_key.data(), 16);
        return true;
    };

    SignalingService sig;
    std::string err;
    CHECK(sig.init(good_keys, tmp_dir.string(), 0, alloc_fn, nullptr, err));

    struct SentPkt {
        WireEndpoint to;
        std::vector<uint8_t> data;
    };
    std::vector<SentPkt> sent;
    auto send_fn = [&](const WireEndpoint &to, const uint8_t *d, size_t n) {
        sent.push_back({to, std::vector<uint8_t>(d, d + n)});
    };

    // 1. 无密钥扫描包 & 错密钥信令包 -> 必须 0 字节静默黑洞丢弃！
    const WireEndpoint scanner_ep{0xCB007101u, 44444u};
    const uint8_t junk[] = {0x0E, 1, 1, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    sig.on_datagram(scanner_ep, junk, sizeof(junk), 1000, send_fn);
    CHECK(sent.empty());

    SignalHeader bad_h{kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 1, 1000};
    SignalClientConnectReq bad_req{"123456789", false, {}};
    const std::vector<uint8_t> bad_wire =
        seal_signal_frame(bad_h, encode_client_connect_req(bad_req).data(), encode_client_connect_req(bad_req).size(),
                          bad_keys.client_to_server);
    sig.on_datagram(scanner_ep, bad_wire.data(), bad_wire.size(), 1000, send_fn);
    CHECK(sent.empty() && sig.stats().auth_drops_silent == 2);

    // 1b. 不足 9 位的旧版 6 位 ID 在协议解码层必须直接拒收！
    {
        const auto short_body = encode_client_connect_req({"123456", false, {}});
        SignalClientConnectReq decoded_short{};
        CHECK(!decode_client_connect_req(short_body.data(), short_body.size(), decoded_short));
    }

    // 2. Host A 正常完成 HELLO -> CHALLENGE -> ECDSA REGISTER
    HostIdentity host_a{}, host_b{};
    CHECK(generate_ephemeral_identity(host_a, err));
    CHECK(generate_ephemeral_identity(host_b, err));
    host_a.device_id = "654321098";
    host_b.device_id = "654321098"; // 故意制造 9 位 ID 碰撞！

    auto register_host = [&](const HostIdentity &hid, const WireEndpoint &ep, bool allow_reassign,
                             SignalStatus &out_status, std::string &out_assigned_id,
                             std::array<uint8_t, 16> &out_host_token) {
        std::array<uint8_t, kP256UncompressedPubKeySize> pub{};
        std::array<uint8_t, 32> fp{};
        CHECK(extract_p256_pubkey_and_fingerprint(hid.cert_pem, pub, fp, err));

        SignalHostHello hello{hid.device_id, fp, pub, {{0xC0A8010Au, 36880u}}};
        const auto hello_body = encode_host_hello(hello);
        SignalHeader h1{kSignalProtocolVersion, SignalOp::host_hello, SignalStatus::ok, 10, 2000};
        const auto w1 = seal_signal_frame(h1, hello_body.data(), hello_body.size(), good_keys.client_to_server);
        sent.clear();
        sig.on_datagram(ep, w1.data(), w1.size(), 2000, send_fn);
        CHECK(sent.size() == 1);

        SignalHeader rh{};
        std::vector<uint8_t> rbody;
        CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), good_keys.server_to_client, rh, rbody));
        CHECK(rh.op == SignalOp::server_challenge);
        SignalServerChallenge ch{};
        CHECK(decode_server_challenge(rbody.data(), rbody.size(), ch));
        CHECK(ch.observed_srflx == ep);

        SignalHostRegister reg{};
        reg.device_id = hid.device_id;
        reg.cert_fingerprint = fp;
        reg.pubkey_p256 = pub;
        reg.lan_candidates = hello.lan_candidates;
        reg.cookie = ch.cookie;
        reg.allow_reassign = allow_reassign;
        CHECK(sign_host_registration(hid.key_pem, reg.device_id, fp, ch.cookie, 2100, reg.ecdsa_signature, err));
        const auto reg_body = encode_host_register(reg);
        SignalHeader h2{kSignalProtocolVersion, SignalOp::host_register, SignalStatus::ok, 11, 2100};
        const auto w2 = seal_signal_frame(h2, reg_body.data(), reg_body.size(), good_keys.client_to_server);
        sent.clear();
        sig.on_datagram(ep, w2.data(), w2.size(), 2100, send_fn);
        CHECK(sent.size() == 1);

        CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), good_keys.server_to_client, rh, rbody));
        CHECK(rh.op == SignalOp::host_register_ack);
        out_status = rh.status;
        if (rh.status == SignalStatus::ok || rh.status == SignalStatus::id_reassigned) {
            SignalHostRegisterAck ack{};
            CHECK(decode_host_register_ack(rbody.data(), rbody.size(), ack));
            out_assigned_id = ack.assigned_device_id;
            out_host_token = ack.host_token;
        }
    };

    SignalStatus st_a{};
    std::string id_a;
    std::array<uint8_t, 16> token_a{};
    register_host(host_a, WireEndpoint{0xC6336401u, 36880u}, true, st_a, id_a, token_a);
    CHECK(st_a == SignalStatus::ok && id_a == "654321098");

    // 3. Host B 用不同公钥申请同一个 ID 654321098 -> 服务器自动重分配新空闲 9 位 ID！
    SignalStatus st_b{};
    std::string id_b;
    std::array<uint8_t, 16> token_b{};
    register_host(host_b, WireEndpoint{0xC6336402u, 36880u}, true, st_b, id_b, token_b);
    CHECK(st_b == SignalStatus::id_reassigned && id_b != "654321098" && id_b.size() == 9 && is_valid_device_id(id_b));

    // 4. Client 呼叫在线的 Host A -> 下发 SESSION_OFFER + CONNECT_GRANT（携带自定义中继端口 45000）
    SignalClientConnectReq creq{"654321098", false, {}};
    for (uint32_t i = 0; i < kMaxWanCandidates; ++i) {
        creq.client_lan_candidates.push_back({0xC0A80114u + i, 52000u});
    }
    const auto cbody = encode_client_connect_req(creq);
    SignalHeader chdr{kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 99, 2500};
    const auto cwire = seal_signal_frame(chdr, cbody.data(), cbody.size(), good_keys.client_to_server);
    sent.clear();
    const WireEndpoint observed_client{0xC633640Au, 52000u};
    sig.on_datagram(observed_client, cwire.data(), cwire.size(), 2500, send_fn);
    CHECK(sent.size() == 2);

    SignalHeader gh{};
    std::vector<uint8_t> gbody;
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), good_keys.server_to_client, gh, gbody));
    CHECK(gh.op == SignalOp::session_offer);
    SignalSessionOffer offer{};
    CHECK(decode_and_verify_session_offer(gbody.data(), gbody.size(), token_a, offer));
    CHECK(offer.client_candidates.size() == kMaxWanCandidates && offer.client_candidates.back() == observed_client);
    CHECK(open_signal_frame(sent[1].data.data(), sent[1].data.size(), good_keys.server_to_client, gh, gbody));
    CHECK(gh.op == SignalOp::connect_grant && gh.status == SignalStatus::ok);
    SignalConnectGrant grant{};
    CHECK(decode_connect_grant(gbody.data(), gbody.size(), grant));
    CHECK(grant.host_device_id == "654321098" && grant.relay_endpoint.port_be == 45000 && grant.host_candidates.size() == 2);
    const WireEndpoint observed_host{0xC6336401u, 36880u};
    CHECK(!grant.host_candidates.empty() && grant.host_candidates.back() == observed_host);

    // 5. 隔代重放防御：灌入 120 个合法新信令包（超过旧版 64 槽位上限）后重放 cwire，仍必须被 Nonce 缓存拦截！
    for (uint32_t i = 0; i < 120; ++i) {
        SignalClientConnectReq probe_req{"999999999", false, {}};
        const auto pbody = encode_client_connect_req(probe_req);
        SignalHeader phdr{kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 200 + i, 3000 + i};
        const auto pwire = seal_signal_frame(phdr, pbody.data(), pbody.size(), good_keys.client_to_server);
        sig.on_datagram(WireEndpoint{0x0A100001u + i, 53000u}, pwire.data(), pwire.size(), 3000 + i, send_fn);
    }
    const uint64_t replays_before = sig.stats().replay_drops;
    sent.clear();
    sig.on_datagram(WireEndpoint{0xC633640Au, 52000u}, cwire.data(), cwire.size(), 3500, send_fn);
    CHECK(sent.empty() && sig.stats().replay_drops == replays_before + 1);

    // 6. 被控端单调时间戳窗口防御：推进 Host A 心跳时间戳后，过期时间戳即使换全新 AEAD Nonce 也必须被拒收！
    SignalHostHeartbeat hb_fresh{};
    hb_fresh.device_id = id_a;
    hb_fresh.lan_candidates = {{0xC0A8010Au, 36880u}};
    const auto hb_body = encode_host_heartbeat(hb_fresh, token_a);
    SignalHeader hb_hdr_new{kSignalProtocolVersion, SignalOp::host_heartbeat, SignalStatus::ok, 500, 100000};
    const auto hb_wire_new = seal_signal_frame(hb_hdr_new, hb_body.data(), hb_body.size(), good_keys.client_to_server);
    sent.clear();
    sig.on_datagram(WireEndpoint{0xC6336401u, 36880u}, hb_wire_new.data(), hb_wire_new.size(), 10000, send_fn);
    CHECK(sent.size() == 1);

    SignalHeader hb_hdr_stale{kSignalProtocolVersion, SignalOp::host_heartbeat, SignalStatus::ok, 501, 50000};
    const auto hb_wire_stale =
        seal_signal_frame(hb_hdr_stale, hb_body.data(), hb_body.size(), good_keys.client_to_server);
    sent.clear();
    sig.on_datagram(WireEndpoint{0xC6336401u, 36880u}, hb_wire_stale.data(), hb_wire_stale.size(), 11000, send_fn);
    CHECK(sent.empty() && sig.stats().replay_drops == replays_before + 2);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_signal_aead_confidentiality_and_tamper()
{
    ServerAuthKeys keys{};
    CHECK(derive_server_auth_keys("pfk_ConfidentialityCheckKey12345", keys));

    SignalConnectGrant grant{};
    grant.offer_id = 0x1122334455667788ull;
    grant.host_device_id = "888777666";
    grant.host_cert_fingerprint.fill(0xAB);
    grant.session_nonce.fill(0xCD);
    grant.relay_endpoint = {0xCB007109u, 36881u};
    grant.slot_token24 = make_slot_token24(5, 1234);
    grant.client_bind_key.fill(0xEF);
    grant.host_candidates = {{0xC0A83263u, 36880u}};

    const std::vector<uint8_t> plain = encode_connect_grant(grant);
    SignalHeader hdr{kSignalProtocolVersion, SignalOp::connect_grant, SignalStatus::ok, 0xCAFEBABEu, 0x0102030405060708ull};

    const std::vector<uint8_t> wire1 = seal_signal_frame(hdr, plain.data(), plain.size(), keys.server_to_client);
    const std::vector<uint8_t> wire2 = seal_signal_frame(hdr, plain.data(), plain.size(), keys.server_to_client);
    CHECK(wire1.size() == kSignalFrameOverhead + plain.size());
    CHECK(wire2.size() == wire1.size());
    CHECK(wire1[0] == kWireSignalFrame && wire2[0] == kWireSignalFrame);
    // 随机 Nonce + 子密钥派生确保两次封装密文完全不同
    CHECK(wire1 != wire2);

    // 线路密文中绝不能出现明文 device_id、bind_key、session_nonce、证书指纹或内网候选 IP！
    auto contains_seq = [](const std::vector<uint8_t> &hay, const uint8_t *needle, size_t nlen) {
        return std::search(hay.begin(), hay.end(), needle, needle + nlen) != hay.end();
    };
    CHECK(!contains_seq(wire1, reinterpret_cast<const uint8_t *>("888777666"), 9));
    CHECK(!contains_seq(wire1, grant.client_bind_key.data(), grant.client_bind_key.size()));
    CHECK(!contains_seq(wire1, grant.session_nonce.data(), grant.session_nonce.size()));
    CHECK(!contains_seq(wire1, grant.host_cert_fingerprint.data(), 16));
    const uint8_t lan_ip_be[4] = {0xC0, 0xA8, 0x32, 0x63};
    CHECK(!contains_seq(wire1, lan_ip_be, sizeof(lan_ip_be)));

    // 正确密钥解密还原
    SignalHeader out_hdr{};
    std::vector<uint8_t> out_body;
    std::array<uint8_t, kSignalNonceSize> out_nonce{};
    CHECK(open_signal_frame(wire1.data(), wire1.size(), keys.server_to_client, out_hdr, out_body, &out_nonce));
    CHECK(out_hdr.version == kSignalProtocolVersion && out_hdr.op == SignalOp::connect_grant
          && out_hdr.request_id == 0xCAFEBABEu && out_hdr.timestamp_ms == 0x0102030405060708ull);
    CHECK(out_body == plain);
    CHECK(std::memcmp(out_nonce.data(), wire1.data() + 1, kSignalNonceSize) == 0);

    // 方向密钥隔离：拿 client_to_server 无法解 server_to_client 的包
    CHECK(!open_signal_frame(wire1.data(), wire1.size(), keys.client_to_server, out_hdr, out_body));

    // 篡改外层标记/Nonce (AAD)、密文任意字节或末尾 GCM Tag 均必须验签失败
    for (size_t pos : {size_t(0), size_t(4), kSignalOuterAadSize, wire1.size() / 2, wire1.size() - 1}) {
        std::vector<uint8_t> tampered = wire1;
        tampered[pos] ^= 0x01;
        CHECK(!open_signal_frame(tampered.data(), tampered.size(), keys.server_to_client, out_hdr, out_body));
    }
}

std::vector<uint8_t> build_mock_stun_response(const uint8_t req[kStunHeaderSize], const WireEndpoint &mapped,
                                              bool use_xor_attr)
{
    std::vector<uint8_t> resp(kStunHeaderSize + 12, 0);
    resp[0] = 0x01;
    resp[1] = 0x01; // Binding Success Response
    resp[2] = 0x00;
    resp[3] = 12;   // 12-byte attribute
    resp[4] = 0x21;
    resp[5] = 0x12;
    resp[6] = 0xA4;
    resp[7] = 0x42;
    std::memcpy(resp.data() + 8, req + 8, 12);

    const uint16_t attr_type = use_xor_attr ? 0x0020u : 0x0001u;
    resp[20] = static_cast<uint8_t>(attr_type >> 8);
    resp[21] = static_cast<uint8_t>(attr_type & 0xFFu);
    resp[22] = 0x00;
    resp[23] = 0x08;
    resp[24] = 0x00;
    resp[25] = 0x01; // IPv4

    const uint16_t enc_port =
        use_xor_attr ? static_cast<uint16_t>(mapped.port_be ^ static_cast<uint16_t>(kStunMagicCookie >> 16))
                     : mapped.port_be;
    const uint32_t enc_addr = use_xor_attr ? (mapped.addr_be ^ kStunMagicCookie) : mapped.addr_be;
    resp[26] = static_cast<uint8_t>(enc_port >> 8);
    resp[27] = static_cast<uint8_t>(enc_port & 0xFFu);
    resp[28] = static_cast<uint8_t>((enc_addr >> 24) & 0xFFu);
    resp[29] = static_cast<uint8_t>((enc_addr >> 16) & 0xFFu);
    resp[30] = static_cast<uint8_t>((enc_addr >> 8) & 0xFFu);
    resp[31] = static_cast<uint8_t>(enc_addr & 0xFFu);
    return resp;
}

void set_test_env(const char *name, const char *val)
{
#if defined(_WIN32)
    _putenv_s(name, val != nullptr ? val : "");
#else
    if (val == nullptr || val[0] == '\0') {
        unsetenv(name);
    } else {
        setenv(name, val, 1);
    }
#endif
}

void test_stun_rfc5389_and_ipv4_classification()
{
    // RFC 9443 首字节 0x00..0x03 仅归 STUN，与 WAN / QUIC / 媒体零重叠。
    for (uint8_t b = 0; b <= 3; ++b) {
        CHECK(is_stun_packet_byte(b));
        CHECK(!is_wan_packet_byte(b));
        CHECK(!is_quic_packet(&b, 1));
        PacketType mt{};
        CHECK(!classify(&b, 1, mt));
    }
    CHECK(!is_stun_packet_byte(kWireRelayC2H));
    CHECK(!is_stun_packet_byte(kWireSignalFrame));

    // 公网 vs 私有/特殊地址分类（确保 SNAT 10.91.0.1 被识别为非公网，真实公网与测试公网段识别为公网）。
    CHECK(is_public_ipv4(0x01010101u));  // 1.1.1.1
    CHECK(is_public_ipv4(0x08080808u));  // 8.8.8.8
    CHECK(is_public_ipv4(0xC6336401u));  // 198.51.100.1
    CHECK(!is_public_ipv4(0x0A5B0001u)); // 10.91.0.1 (SNAT)
    CHECK(!is_public_ipv4(0xC0A80AF8u)); // 192.168.10.248
    CHECK(!is_public_ipv4(0xAC197001u)); // 172.25.112.1
    CHECK(!is_public_ipv4(0x64400001u)); // 100.64.0.1 (CGNAT)
    CHECK(!is_public_ipv4(0x7F000001u)); // 127.0.0.1
    CHECK(!is_public_ipv4(0xA9FE0101u)); // 169.254.1.1
    CHECK(!is_public_ipv4(0xC6120001u)); // 198.18.0.1 (Fake-IP)
    CHECK(!is_public_ipv4(0xE0000001u)); // 224.0.0.1 (Multicast)

    // RFC 5389 Binding Request & XOR-MAPPED-ADDRESS / MAPPED-ADDRESS 解析与防篡改。
    std::array<uint8_t, 12> tx{};
    CHECK(random_bytes_csprng(tx.data(), tx.size()));
    uint8_t req[kStunHeaderSize];
    build_stun_binding_request(tx, req);
    CHECK(req[0] == 0x00 && req[1] == 0x01 && req[4] == 0x21 && req[5] == 0x12 && req[6] == 0xA4 && req[7] == 0x42);

    const WireEndpoint expected{0xC0000221u, 54321u};
    const auto resp_xor = build_mock_stun_response(req, expected, true);
    WireEndpoint parsed{};
    CHECK(parse_stun_binding_response(resp_xor.data(), resp_xor.size(), tx, parsed));
    CHECK(parsed == expected);

    const auto resp_raw = build_mock_stun_response(req, expected, false);
    WireEndpoint parsed_raw{};
    CHECK(parse_stun_binding_response(resp_raw.data(), resp_raw.size(), tx, parsed_raw));
    CHECK(parsed_raw == expected);

    // 错 tx_id / 错 cookie / 截断包必须拒收。
    auto wrong_tx = tx;
    wrong_tx[0] ^= 0xFF;
    CHECK(!parse_stun_binding_response(resp_xor.data(), resp_xor.size(), wrong_tx, parsed));
    auto bad_cookie = resp_xor;
    bad_cookie[5] ^= 0x01;
    CHECK(!parse_stun_binding_response(bad_cookie.data(), bad_cookie.size(), tx, parsed));
    CHECK(!parse_stun_binding_response(resp_xor.data(), 18, tx, parsed));
}

void test_signaling_stun_priority_over_snat_src()
{
    const std::filesystem::path tmp_dir = make_unique_test_dir("pf_wan_stun_prio_test");
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    ServerAuthKeys keys{};
    CHECK(derive_server_auth_keys("pfk_StunPriorityTestKey0000000000001", keys));

    auto alloc_fn = [](RelayAllocation &out) -> bool {
        out.worker_index = 0;
        out.relay_port = 36881;
        out.slot_token24 = make_slot_token24(1, 7);
        random_bytes_csprng(out.client_bind_key.data(), 16);
        random_bytes_csprng(out.host_bind_key.data(), 16);
        return true;
    };

    SignalingService sig;
    std::string err;
    CHECK(sig.init(keys, tmp_dir.string(), 0xC633642Au, alloc_fn, nullptr, err));

    struct SentPkt {
        WireEndpoint to;
        std::vector<uint8_t> data;
    };
    std::vector<SentPkt> sent;
    auto send_fn = [&](const WireEndpoint &to, const uint8_t *d, size_t n) {
        sent.push_back({to, std::vector<uint8_t>(d, d + n)});
    };

    // 模拟服务端位于 SNAT 之后：recvfrom 看到的是 10.91.0.1:41455，而被控端上报了 7 个内网 + 1 个 STUN 公网地址！
    HostIdentity hid{};
    CHECK(generate_ephemeral_identity(hid, err));
    hid.device_id = "777888999";
    std::array<uint8_t, kP256UncompressedPubKeySize> pub{};
    std::array<uint8_t, 32> fp{};
    CHECK(extract_p256_pubkey_and_fingerprint(hid.cert_pem, pub, fp, err));

    const WireEndpoint snat_host_src{0x0A5B0001u, 41455u}; // 10.91.0.1:41455
    const WireEndpoint host_stun{0xC6336414u, 36880u};     // 198.51.100.20:36880
    std::vector<WireEndpoint> host_reported;
    for (uint32_t i = 0; i < 7; ++i) {
        host_reported.push_back({0xC0A80A01u + i, 36880u});
    }
    host_reported.push_back(host_stun); // 故意放在第 8 位，验证服务端会把公网 STUN 提到首位且不丢弃！

    SignalHostHello hello{hid.device_id, fp, pub, host_reported};
    const auto w1 = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_hello, SignalStatus::ok, 1, 1000},
                                      encode_host_hello(hello).data(), encode_host_hello(hello).size(),
                                      keys.client_to_server);
    sig.on_datagram(snat_host_src, w1.data(), w1.size(), 1000, send_fn);
    CHECK(sent.size() == 1);
    SignalHeader rh{};
    std::vector<uint8_t> rbody;
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalServerChallenge ch{};
    CHECK(decode_server_challenge(rbody.data(), rbody.size(), ch));

    SignalHostRegister reg{};
    reg.device_id = hid.device_id;
    reg.cert_fingerprint = fp;
    reg.pubkey_p256 = pub;
    reg.lan_candidates = host_reported;
    reg.cookie = ch.cookie;
    reg.allow_reassign = true;
    CHECK(sign_host_registration(hid.key_pem, reg.device_id, fp, ch.cookie, 1100, reg.ecdsa_signature, err));
    const auto reg_body = encode_host_register(reg);
    const auto w2 = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_register, SignalStatus::ok, 2, 1100},
                                      reg_body.data(), reg_body.size(), keys.client_to_server);
    sent.clear();
    sig.on_datagram(snat_host_src, w2.data(), w2.size(), 1100, send_fn);
    CHECK(sent.size() == 1);
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalHostRegisterAck rack{};
    CHECK(decode_host_register_ack(rbody.data(), rbody.size(), rack));

    // 控制端同样经由 SNAT 10.91.0.1:41454 抵达，上报了 STUN 公网地址 + 1 个内网地址。
    const WireEndpoint snat_client_src{0x0A5B0001u, 41454u};
    const WireEndpoint client_stun{0xCB00711Eu, 55000u}; // 203.0.113.30:55000
    const WireEndpoint client_lan{0xC0A80AF8u, 55000u};  // 192.168.10.248:55000
    SignalClientConnectReq creq{"777888999", false, {client_lan, client_stun}};
    const auto cbody = encode_client_connect_req(creq);
    const auto cwire =
        seal_signal_frame({kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 3, 1200},
                          cbody.data(), cbody.size(), keys.client_to_server);
    sent.clear();
    sig.on_datagram(snat_client_src, cwire.data(), cwire.size(), 1200, send_fn);
    CHECK(sent.size() == 2);

    // 验证发给被控端的 client_candidates：STUN 公网在第 0 位，LAN 第 1 位，recvfrom src 在末尾作备选！
    CHECK(sent[0].to == snat_host_src); // 信令回包仍走 recvfrom src 保证经 SNAT 回达
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalSessionOffer offer{};
    CHECK(decode_and_verify_session_offer(rbody.data(), rbody.size(), rack.host_token, offer));
    CHECK(offer.client_candidates.size() == 3);
    CHECK(offer.client_candidates[0] == client_stun);
    CHECK(offer.client_candidates[1] == client_lan);
    CHECK(offer.client_candidates[2] == snat_client_src);

    // 验证发给控制端的 host_candidates：即使被控端上报了 7 个 LAN + 1 个 STUN，公网 STUN 仍排第 0 位，SNAT src 排末尾！
    CHECK(sent[1].to == snat_client_src);
    CHECK(open_signal_frame(sent[1].data.data(), sent[1].data.size(), keys.server_to_client, rh, rbody));
    SignalConnectGrant grant{};
    CHECK(decode_connect_grant(rbody.data(), rbody.size(), grant));
    CHECK(grant.host_candidates.size() == kMaxWanCandidates);
    CHECK(grant.host_candidates[0] == host_stun);
    CHECK(grant.host_candidates.back() == snat_host_src);

    // 若客户端上报的 STUN 与 recvfrom src 相同（无 SNAT 正常服务器），应自动去重不重复下发。
    SignalClientConnectReq creq_same{"777888999", false, {client_stun, client_lan}};
    const auto cbody2 = encode_client_connect_req(creq_same);
    const auto cwire2 =
        seal_signal_frame({kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 4, 1300},
                          cbody2.data(), cbody2.size(), keys.client_to_server);
    sent.clear();
    sig.on_datagram(client_stun, cwire2.data(), cwire2.size(), 1300, send_fn);
    CHECK(sent.size() == 2);
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalSessionOffer offer2{};
    CHECK(decode_and_verify_session_offer(rbody.data(), rbody.size(), rack.host_token, offer2));
    CHECK(offer2.client_candidates.size() == 2 && offer2.client_candidates[0] == client_stun
          && offer2.client_candidates[1] == client_lan);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_stun_gatherer_and_connector_flow()
{
    std::string err;
    UdpSocket stun1, stun2, client_sock, srv_sink;
    CHECK(stun1.open("127.0.0.1", 0, err));
    CHECK(stun2.open("127.0.0.1", 0, err));
    CHECK(client_sock.open("127.0.0.1", 0, err));
    CHECK(srv_sink.open("127.0.0.1", 0, err));

    // 1. 双 STUN 服务器返回同 IP 不同端口 -> 准确识别对称 NAT 并去重；若不同 IP 则保留两个。
    const std::string stun_env = to_string(stun1.local_endpoint()) + "," + to_string(stun2.local_endpoint());
    set_test_env("PF_STUN_SERVERS", stun_env.c_str());

    ClientWanConnector conn;
    const char *kTestServerKey = "pfk_StunConnectorTestKey000000000001";
    CHECK(conn.init(to_string(srv_sink.local_endpoint()), kTestServerKey, "123456789", client_sock.port(), false,
                    err));
    conn.start_attempt(1000000, client_sock);
    CHECK(conn.state() == ClientWanConnector::State::gathering_stun);

    // Mock STUN #1 和 #2 回复相同 IP、不同端口（模拟对称 NAT）。
    uint8_t buf[256];
    Endpoint from{};
    int n1 = stun1.receive(buf, sizeof(buf), 500, &from);
    CHECK(n1 == static_cast<int>(kStunHeaderSize));
    const auto r1 = build_mock_stun_response(buf, WireEndpoint{0xC0000221u, 26868u}, true);
    CHECK(stun1.send_to(from, r1.data(), r1.size()));

    int n2 = stun2.receive(buf, sizeof(buf), 500, &from);
    CHECK(n2 == static_cast<int>(kStunHeaderSize));
    const auto r2 = build_mock_stun_response(buf, WireEndpoint{0xC0000221u, 26891u}, true);
    CHECK(stun2.send_to(from, r2.data(), r2.size()));

    // 客户端收到两个 STUN 回包后立即结束 gathering_stun 并向信令服务器发出 client_connect_req！
    for (int i = 0; i < 2; ++i) {
        const int rn = client_sock.receive(buf, sizeof(buf), 500, &from);
        CHECK(rn > 0);
        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(conn.on_datagram(from, buf, static_cast<size_t>(rn), 1020000 + i * 5000, client_sock, inner, inner_sz)
              == ClientWanConnector::InboundAction::consumed);
    }
    CHECK(conn.state() == ClientWanConnector::State::requesting_grant);
    CHECK(conn.stun_candidates().size() == 1 && conn.stun_candidates()[0] == (WireEndpoint{0xC0000221u, 26891u}));

    // 验证发出给 srv_sink 的 client_connect_req 首选候选就是 STUN 上报地址！
    const int sn = srv_sink.receive(buf, sizeof(buf), 500, &from);
    CHECK(sn > 0);
    ServerAuthKeys auth{};
    CHECK(derive_server_auth_keys(kTestServerKey, auth));
    SignalHeader sh{};
    std::vector<uint8_t> sbody;
    CHECK(open_signal_frame(buf, static_cast<size_t>(sn), auth.client_to_server, sh, sbody));
    CHECK(sh.op == SignalOp::client_connect_req);
    SignalClientConnectReq decoded_req{};
    CHECK(decode_client_connect_req(sbody.data(), sbody.size(), decoded_req));
    CHECK(!decoded_req.client_lan_candidates.empty()
          && decoded_req.client_lan_candidates[0] == (WireEndpoint{0xC0000221u, 26891u}));

    // 2. STUN 黑洞超时验证：STUN 服务器无响应时，超过 180 ms 自动继续发起 client_connect_req，绝不卡死。
    UdpSocket blackhole_stun, client_sock2, srv_sink2;
    CHECK(blackhole_stun.open("127.0.0.1", 0, err));
    CHECK(client_sock2.open("127.0.0.1", 0, err));
    CHECK(srv_sink2.open("127.0.0.1", 0, err));
    const std::string bh_env = to_string(blackhole_stun.local_endpoint());
    set_test_env("PF_STUN_SERVERS", bh_env.c_str());

    ClientWanConnector conn_timeout;
    CHECK(conn_timeout.init(to_string(srv_sink2.local_endpoint()), kTestServerKey, "123456789", client_sock2.port(),
                            false, err));
    conn_timeout.start_attempt(2000000, client_sock2);
    CHECK(conn_timeout.state() == ClientWanConnector::State::gathering_stun);
    conn_timeout.tick(2090000, client_sock2); // +90 ms 仍在等待并重传
    CHECK(conn_timeout.state() == ClientWanConnector::State::gathering_stun);
    conn_timeout.tick(2190000, client_sock2); // +190 ms 超过 180 ms 上限，立刻转入 requesting_grant
    CHECK(conn_timeout.state() == ClientWanConnector::State::requesting_grant);
    CHECK(srv_sink2.receive(buf, sizeof(buf), 500, &from) > 0);

    // 3. HostSignalingAgent 在线后收到 STUN 回包：立刻补发心跳将 STUN 公网地址同步到服务端，且不同公网 IP 最多保留 2 个。
    UdpSocket h_stun1, h_stun2, host_sock, h_srv_sock;
    CHECK(h_stun1.open("127.0.0.1", 0, err));
    CHECK(h_stun2.open("127.0.0.1", 0, err));
    CHECK(host_sock.open("127.0.0.1", 0, err));
    CHECK(h_srv_sock.open("127.0.0.1", 0, err));
    const std::string h_stun_env = to_string(h_stun1.local_endpoint()) + "," + to_string(h_stun2.local_endpoint());
    set_test_env("PF_STUN_SERVERS", h_stun_env.c_str());

    HostIdentity hid{};
    CHECK(generate_ephemeral_identity(hid, err));
    HostSignalingAgent host_agent;
    CHECK(host_agent.init(to_string(h_srv_sock.local_endpoint()), kTestServerKey, host_sock.port(), hid, true, {},
                          err));
    host_agent.tick(3000000, false, host_sock);

    // 消耗 host_hello 并喂入 STUN #1 (直连公网 IP) 与 STUN #2 (第二公网 IP)。
    CHECK(h_srv_sock.receive(buf, sizeof(buf), 500, &from) > 0);
    int hn1 = h_stun1.receive(buf, sizeof(buf), 500, &from);
    CHECK(hn1 == static_cast<int>(kStunHeaderSize));
    const auto hr1 = build_mock_stun_response(buf, WireEndpoint{0xC0000221u, 36880u}, true);
    CHECK(h_stun1.send_to(from, hr1.data(), hr1.size()));

    int hn2 = h_stun2.receive(buf, sizeof(buf), 500, &from);
    CHECK(hn2 == static_cast<int>(kStunHeaderSize));
    const auto hr2 = build_mock_stun_response(buf, WireEndpoint{0xC633642Au, 40001u}, true);
    CHECK(h_stun2.send_to(from, hr2.data(), hr2.size()));

    for (int i = 0; i < 2; ++i) {
        const int rn = host_sock.receive(buf, sizeof(buf), 500, &from);
        CHECK(rn > 0);
        Endpoint lp{};
        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(host_agent.on_datagram(from, buf, static_cast<size_t>(rn), 3050000 + i * 5000, false, host_sock, lp,
                                     inner, inner_sz)
              == HostSignalingAgent::InboundAction::consumed);
    }
    CHECK(host_agent.stun_candidates().size() == 2);
    if (host_agent.stun_candidates().size() == 2) {
        CHECK(host_agent.stun_candidates()[0] == (WireEndpoint{0xC0000221u, 36880u})
              || host_agent.stun_candidates()[1] == (WireEndpoint{0xC0000221u, 36880u}));
    }

    // 推进到下一次 hello 重试，验证携带的两个 STUN 公网地址均已排在 lan_candidates 最前！
    host_agent.tick(3600000, false, host_sock);
    const int hsn = h_srv_sock.receive(buf, sizeof(buf), 500, &from);
    CHECK(hsn > 0);
    CHECK(open_signal_frame(buf, static_cast<size_t>(hsn), auth.client_to_server, sh, sbody));
    CHECK(sh.op == SignalOp::host_hello);
    SignalHostHello decoded_hello{};
    CHECK(decode_host_hello(sbody.data(), sbody.size(), decoded_hello));
    CHECK(decoded_hello.lan_candidates.size() >= 2);
    if (decoded_hello.lan_candidates.size() >= 2) {
        CHECK(is_public_ipv4(decoded_hello.lan_candidates[0].addr_be));
        CHECK(is_public_ipv4(decoded_hello.lan_candidates[1].addr_be));
    }

    // 4. 多 WAN / ECMP 双公网出口验证：首个 STUN 在 5 ms 快速返回 WAN #2，第二个 STUN 在 45 ms 返回 WAN #1，
    //    第 3 个慢节点未回包时，60 ms 宽限期能完整收齐两个不同公网 IP 后再发出 CONNECT_REQ，确保对端同时向双 WAN 打洞！
    UdpSocket mw_stun_fast, mw_stun_second, mw_stun_slow, mw_client_sock, mw_srv_sink;
    CHECK(mw_stun_fast.open("127.0.0.1", 0, err));
    CHECK(mw_stun_second.open("127.0.0.1", 0, err));
    CHECK(mw_stun_slow.open("127.0.0.1", 0, err));
    CHECK(mw_client_sock.open("127.0.0.1", 0, err));
    CHECK(mw_srv_sink.open("127.0.0.1", 0, err));
    const std::string mw_env = to_string(mw_stun_fast.local_endpoint()) + ","
        + to_string(mw_stun_second.local_endpoint()) + "," + to_string(mw_stun_slow.local_endpoint());
    set_test_env("PF_STUN_SERVERS", mw_env.c_str());

    ClientWanConnector mw_conn;
    CHECK(mw_conn.init(to_string(mw_srv_sink.local_endpoint()), kTestServerKey, "123456789", mw_client_sock.port(),
                       false, err));
    mw_conn.start_attempt(4000000, mw_client_sock);
    CHECK(mw_conn.state() == ClientWanConnector::State::gathering_stun);

    // T=+5ms WAN #2 先回包；此时还有未响应的探测，应继续在 60ms 宽限窗口内等待 WAN #1。
    CHECK(mw_stun_fast.receive(buf, sizeof(buf), 500, &from) == static_cast<int>(kStunHeaderSize));
    const auto mw_r1 = build_mock_stun_response(buf, WireEndpoint{0x3D9D1015u, 47994u}, true); // 61.157.16.21:47994
    CHECK(mw_stun_fast.send_to(from, mw_r1.data(), mw_r1.size()));
    {
        const int rn = mw_client_sock.receive(buf, sizeof(buf), 500, &from);
        CHECK(rn > 0);
        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(mw_conn.on_datagram(from, buf, static_cast<size_t>(rn), 4005000, mw_client_sock, inner, inner_sz)
              == ClientWanConnector::InboundAction::consumed);
    }
    mw_conn.tick(4035000, mw_client_sock); // +30ms after first reply (< 60ms grace): 仍在等待第二个出口
    CHECK(mw_conn.state() == ClientWanConnector::State::gathering_stun);

    // T=+45ms WAN #1 回包（182.150.55.151:47994），双公网出口均被收录！
    CHECK(mw_stun_second.receive(buf, sizeof(buf), 500, &from) == static_cast<int>(kStunHeaderSize));
    const auto mw_r2 = build_mock_stun_response(buf, WireEndpoint{0xB6963797u, 47994u}, true); // 182.150.55.151:47994
    CHECK(mw_stun_second.send_to(from, mw_r2.data(), mw_r2.size()));
    {
        const int rn = mw_client_sock.receive(buf, sizeof(buf), 500, &from);
        CHECK(rn > 0);
        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(mw_conn.on_datagram(from, buf, static_cast<size_t>(rn), 4045000, mw_client_sock, inner, inner_sz)
              == ClientWanConnector::InboundAction::consumed);
    }
    CHECK(mw_conn.stun_candidates().size() == 2);

    // T=+66ms 宽限期满，发出携带双 WAN 公网地址的 client_connect_req！
    mw_conn.tick(4066000, mw_client_sock);
    CHECK(mw_conn.state() == ClientWanConnector::State::requesting_grant);
    {
        const int msn = mw_srv_sink.receive(buf, sizeof(buf), 500, &from);
        CHECK(msn > 0);
        CHECK(open_signal_frame(buf, static_cast<size_t>(msn), auth.client_to_server, sh, sbody));
        SignalClientConnectReq mw_req{};
        CHECK(decode_client_connect_req(sbody.data(), sbody.size(), mw_req));
        CHECK(mw_req.client_lan_candidates.size() >= 2);
        if (mw_req.client_lan_candidates.size() >= 2) {
            CHECK(mw_req.client_lan_candidates[0] == (WireEndpoint{0x3D9D1015u, 47994u}));
            CHECK(mw_req.client_lan_candidates[1] == (WireEndpoint{0xB6963797u, 47994u}));
        }
    }

    set_test_env("PF_STUN_SERVERS", "");
}

void test_signaling_busy_recovery_on_dropped_followup()
{
    const std::filesystem::path tmp_dir = make_unique_test_dir("pf_wan_busy_recovery_test");
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    ServerAuthKeys keys{};
    CHECK(derive_server_auth_keys("pfk_BusyRecoveryTestKey0000000000001", keys));

    uint32_t released_slot = 0;
    auto alloc_fn = [](RelayAllocation &out) -> bool {
        out.worker_index = 0;
        out.relay_port = 36881;
        out.slot_token24 = make_slot_token24(1, 19);
        random_bytes_csprng(out.client_bind_key.data(), 16);
        random_bytes_csprng(out.host_bind_key.data(), 16);
        return true;
    };
    auto release_fn = [&](uint32_t, uint32_t slot) { released_slot = slot; };

    SignalingService sig;
    std::string err;
    CHECK(sig.init(keys, tmp_dir.string(), 0x7F000001u, alloc_fn, release_fn, err));

    struct SentPkt {
        WireEndpoint to;
        std::vector<uint8_t> data;
    };
    std::vector<SentPkt> sent;
    auto send_fn = [&](const WireEndpoint &to, const uint8_t *d, size_t n) {
        sent.push_back({to, std::vector<uint8_t>(d, d + n)});
    };

    // 1. 注册被控端
    HostIdentity hid{};
    CHECK(generate_ephemeral_identity(hid, err));
    hid.device_id = "612345678";
    std::array<uint8_t, kP256UncompressedPubKeySize> pub{};
    std::array<uint8_t, 32> fp{};
    CHECK(extract_p256_pubkey_and_fingerprint(hid.cert_pem, pub, fp, err));
    const WireEndpoint host_src{0x7F000001u, 36880u};
    const WireEndpoint client_src{0x7F000001u, 45678u};

    SignalHostHello hello{hid.device_id, fp, pub, {host_src}};
    const auto w_hello = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_hello, SignalStatus::ok, 1, 1000},
                                           encode_host_hello(hello).data(), encode_host_hello(hello).size(),
                                           keys.client_to_server);
    sig.on_datagram(host_src, w_hello.data(), w_hello.size(), 1000, send_fn);
    CHECK(sent.size() == 1);
    SignalHeader rh{};
    std::vector<uint8_t> rbody;
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalServerChallenge ch{};
    CHECK(decode_server_challenge(rbody.data(), rbody.size(), ch));
    sent.clear();

    SignalHostRegister reg{};
    reg.device_id = hid.device_id;
    reg.cert_fingerprint = fp;
    reg.pubkey_p256 = pub;
    reg.lan_candidates = {host_src};
    reg.cookie = ch.cookie;
    CHECK(sign_host_registration(hid.key_pem, reg.device_id, fp, ch.cookie, 1100, reg.ecdsa_signature, err));
    const auto w_reg = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_register, SignalStatus::ok, 2, 1100},
                                         encode_host_register(reg).data(), encode_host_register(reg).size(),
                                         keys.client_to_server);
    sig.on_datagram(host_src, w_reg.data(), w_reg.size(), 1100, send_fn);
    CHECK(sent.size() == 1);
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, rh, rbody));
    SignalHostRegisterAck reg_ack{};
    CHECK(decode_host_register_ack(rbody.data(), rbody.size(), reg_ack));
    sent.clear();

    // 2. 控制端通过 ClientWanConnector 发起连接（force_relay=true 跳过 STUN）
    UdpSocket client_sock;
    UdpSocket srv_sink;
    CHECK(client_sock.open("127.0.0.1", 0, err));
    CHECK(srv_sink.open("127.0.0.1", 0, err));
    const std::string srv_addr = to_string(srv_sink.local_endpoint());
    ClientWanConnector conn;
    CHECK(conn.init(srv_addr, "pfk_BusyRecoveryTestKey0000000000001", hid.device_id, client_sock.local_endpoint().port,
                    true, err));
    conn.start_attempt(2'000'000, client_sock);
    CHECK(conn.state() == ClientWanConnector::State::requesting_grant);

    uint8_t buf[2048]{};
    Endpoint from{};
    const int req_len = srv_sink.receive(buf, sizeof(buf), 500, &from);
    CHECK(req_len > 0);
    sig.on_datagram(client_src, buf, static_cast<size_t>(req_len), 2000, send_fn);
    CHECK(sent.size() == 2); // [0]=session_offer -> host, [1]=connect_grant(ok) -> client

    // 3. 控制端先收到 connect_grant(ok) 进入 probing
    const uint8_t *inner = nullptr;
    size_t inner_sz = 0;
    CHECK(conn.on_datagram(srv_sink.local_endpoint(), sent[1].data.data(), sent[1].data.size(), 2'050'000, client_sock,
                           inner, inner_sz)
          == ClientWanConnector::InboundAction::consumed);
    CHECK(conn.state() == ClientWanConnector::State::probing);

    // 4. 被控端因占线回绝 session_offer -> 服务端释放中继槽位并发出首次 connect_grant(busy)，但故意模拟丢包不交给控制端！
    SignalHeader offer_hdr{};
    std::vector<uint8_t> offer_body;
    CHECK(open_signal_frame(sent[0].data.data(), sent[0].data.size(), keys.server_to_client, offer_hdr, offer_body));
    SignalSessionOffer offer{};
    CHECK(decode_and_verify_session_offer(offer_body.data(), offer_body.size(), reg_ack.host_token, offer));
    sent.clear();

    SignalSessionOfferAck reject_ack{};
    reject_ack.offer_id = offer.offer_id;
    reject_ack.accepted = false;
    reject_ack.device_id = hid.device_id;
    const auto w_ack =
        seal_signal_frame({kSignalProtocolVersion, SignalOp::session_offer_ack, SignalStatus::ok, 3, 2060},
                          encode_session_offer_ack(reject_ack, reg_ack.host_token).data(),
                          encode_session_offer_ack(reject_ack, reg_ack.host_token).size(), keys.client_to_server);
    sig.on_datagram(host_src, w_ack.data(), w_ack.size(), 2060, send_fn);
    CHECK(released_slot == make_slot_token24(1, 19));
    CHECK(sent.size() == 1); // 首次 busy follow-up（模拟在公网丢包，不投递给 conn）
    sent.clear();

    // 5. 控制端 950 ms 后处于 ready/probing 且未认证，tick() 自动补发同 request_id 的 client_connect_req；
    //    服务端从 dedup 缓存带 offer_id 补发 connect_grant(busy)，控制端立刻识别为 PF_ERR_BUSY！
    conn.tick(3'000'000, client_sock);
    int retry_len = 0;
    while (true) {
        const int n = srv_sink.receive(buf, sizeof(buf), 100, &from);
        if (n <= 0) break;
        if (buf[0] == kWireSignalFrame) {
            retry_len = n;
            break;
        }
    }
    CHECK(retry_len > 0);
    sig.on_datagram(client_src, buf, static_cast<size_t>(retry_len), 3000, send_fn);
    CHECK(sent.size() == 1);
    CHECK(conn.on_datagram(srv_sink.local_endpoint(), sent[0].data.data(), sent[0].data.size(), 3'010'000, client_sock,
                           inner, inner_sz)
          == ClientWanConnector::InboundAction::consumed);
    CHECK(conn.failed());
    CHECK(conn.permanent_rejection());
    CHECK(conn.error_result() == PF_ERR_BUSY);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_client_post_grant_connect_req_bounded()
{
    ServerAuthKeys keys{};
    const std::string server_key = "pfk_BoundedRetryTestKey0000000000001";
    CHECK(derive_server_auth_keys(server_key, keys));

    auto drain_signal_frames = [](UdpSocket &sink) -> int {
        int count = 0;
        uint8_t buf[2048]{};
        Endpoint from{};
        while (true) {
            const int n = sink.receive(buf, sizeof(buf), 20, &from);
            if (n <= 0) break;
            if (buf[0] == kWireSignalFrame) {
                ++count;
            }
        }
        return count;
    };

    auto setup_probing_connector = [&](ClientWanConnector &conn, UdpSocket &client_sock, UdpSocket &srv_sink,
                                       int64_t grant_ts_us) {
        std::string err;
        CHECK(client_sock.open("127.0.0.1", 0, err));
        CHECK(srv_sink.open("127.0.0.1", 0, err));
        CHECK(conn.init(to_string(srv_sink.local_endpoint()), server_key, "612345678",
                        client_sock.local_endpoint().port, true, err));
        conn.start_attempt(grant_ts_us - 50'000, client_sock);
        CHECK(conn.state() == ClientWanConnector::State::requesting_grant);

        uint8_t buf[2048]{};
        Endpoint from{};
        const int req_len = srv_sink.receive(buf, sizeof(buf), 500, &from);
        CHECK(req_len > 0);
        SignalHeader req_hdr{};
        std::vector<uint8_t> req_body;
        CHECK(open_signal_frame(buf, static_cast<size_t>(req_len), keys.client_to_server, req_hdr, req_body));

        SignalConnectGrant grant{};
        grant.offer_id = 42;
        grant.host_device_id = "612345678";
        grant.host_cert_fingerprint.fill(0xABu);
        grant.session_nonce.fill(0x11u);
        grant.relay_endpoint = endpoint_to_wire(srv_sink.local_endpoint());
        grant.slot_token24 = make_slot_token24(1, 77);
        grant.client_bind_key.fill(0x22u);
        const auto grant_body = encode_connect_grant(grant);
        const auto grant_wire = seal_signal_frame(
            {kSignalProtocolVersion, SignalOp::connect_grant, SignalStatus::ok, req_hdr.request_id,
             static_cast<uint64_t>(grant_ts_us / 1000)},
            grant_body.data(), grant_body.size(), keys.server_to_client);

        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(conn.on_datagram(srv_sink.local_endpoint(), grant_wire.data(), grant_wire.size(), grant_ts_us,
                               client_sock, inner, inner_sz)
              == ClientWanConnector::InboundAction::consumed);
        CHECK(conn.state() == ClientWanConnector::State::probing);
        drain_signal_frames(srv_sink);
    };

    // Case A: Repeated ticks every 950ms in probing/ready while !authenticated_ cap at 4 retries and stop before 5s/10s TTL.
    {
        ClientWanConnector conn;
        UdpSocket client_sock, srv_sink;
        const int64_t t0 = 1'000'000;
        setup_probing_connector(conn, client_sock, srv_sink, t0);

        int total_retries = 0;
        for (int i = 1; i <= 4; ++i) {
            conn.tick(t0 + static_cast<int64_t>(i) * 950'000, client_sock);
            const int got = drain_signal_frames(srv_sink);
            CHECK(got == 1);
            total_retries += got;
        }
        CHECK(total_retries == 4);
        CHECK(conn.state() == ClientWanConnector::State::ready);

        // Further ticks (at +4.75s, +6s, +11s, +15s) MUST NOT emit any more client_connect_req frames.
        for (int64_t dt : {4'750'000ll, 6'000'000ll, 11'000'000ll, 15'000'000ll}) {
            conn.tick(t0 + dt, client_sock);
            CHECK(drain_signal_frames(srv_sink) == 0);
        }
    }

    // Case B: Even with 0 prior retries, once elapsed > 7.5s since attempt start, no retry is ever emitted.
    {
        ClientWanConnector conn;
        UdpSocket client_sock, srv_sink;
        const int64_t t0 = 1'000'000;
        setup_probing_connector(conn, client_sock, srv_sink, t0);

        conn.tick(t0 + 7'600'000, client_sock);
        CHECK(drain_signal_frames(srv_sink) == 0);
        conn.tick(t0 + 11'000'000, client_sock);
        CHECK(drain_signal_frames(srv_sink) == 0);
    }

    // Case C: Delayed connect_grant arriving 6.5s after initial request leaves only ~1s before 7.5s total TTL cutoff.
    {
        ClientWanConnector conn;
        UdpSocket client_sock, srv_sink;
        std::string err;
        CHECK(client_sock.open("127.0.0.1", 0, err));
        CHECK(srv_sink.open("127.0.0.1", 0, err));
        CHECK(conn.init(to_string(srv_sink.local_endpoint()), server_key, "612345678",
                        client_sock.local_endpoint().port, true, err));
        const int64_t t_start = 1'000'000;
        conn.start_attempt(t_start, client_sock);
        uint8_t buf[2048]{};
        Endpoint from{};
        const int req_len = srv_sink.receive(buf, sizeof(buf), 500, &from);
        CHECK(req_len > 0);
        SignalHeader req_hdr{};
        std::vector<uint8_t> req_body;
        CHECK(open_signal_frame(buf, static_cast<size_t>(req_len), keys.client_to_server, req_hdr, req_body));

        const int64_t t_grant = t_start + 6'500'000;
        SignalConnectGrant grant{};
        grant.offer_id = 43;
        grant.host_device_id = "612345678";
        grant.host_cert_fingerprint.fill(0xABu);
        grant.session_nonce.fill(0x12u);
        grant.relay_endpoint = endpoint_to_wire(srv_sink.local_endpoint());
        grant.slot_token24 = make_slot_token24(1, 78);
        grant.client_bind_key.fill(0x23u);
        const auto grant_body = encode_connect_grant(grant);
        const auto grant_wire = seal_signal_frame(
            {kSignalProtocolVersion, SignalOp::connect_grant, SignalStatus::ok, req_hdr.request_id,
             static_cast<uint64_t>(t_grant / 1000)},
            grant_body.data(), grant_body.size(), keys.server_to_client);
        const uint8_t *inner = nullptr;
        size_t inner_sz = 0;
        CHECK(conn.on_datagram(srv_sink.local_endpoint(), grant_wire.data(), grant_wire.size(), t_grant,
                               client_sock, inner, inner_sz)
              == ClientWanConnector::InboundAction::consumed);
        drain_signal_frames(srv_sink);

        // At +0.95s post-grant (7.45s since start): at most 1 retry.
        conn.tick(t_grant + 950'000, client_sock);
        CHECK(drain_signal_frames(srv_sink) == 1);
        // At +1.9s post-grant (8.4s since start > 7.5s cutoff) and later: 0 retries!
        for (int64_t dt : {1'900'000ll, 3'500'000ll, 6'000'000ll}) {
            conn.tick(t_grant + dt, client_sock);
            CHECK(drain_signal_frames(srv_sink) == 0);
        }
    }

    // Case D: Signaling server must never allocate a ghost offer for an already-seen request_id after TTL/re-register.
    {
        const std::filesystem::path tmp_dir = make_unique_test_dir("pf_wan_late_req_dedup_test");
        std::error_code rm_ec;
        std::filesystem::remove_all(tmp_dir, rm_ec);
        int alloc_calls = 0;
        auto alloc_fn = [&](RelayAllocation &out) -> bool {
            ++alloc_calls;
            out.worker_index = 0;
            out.relay_port = 36881;
            out.slot_token24 = make_slot_token24(1, static_cast<uint32_t>(80 + alloc_calls));
            random_bytes_csprng(out.client_bind_key.data(), 16);
            random_bytes_csprng(out.host_bind_key.data(), 16);
            return true;
        };
        SignalingService sig;
        std::string err;
        CHECK(sig.init(keys, tmp_dir.string(), 0x7F000001u, alloc_fn, [](uint32_t, uint32_t) {}, err));
        std::vector<std::pair<WireEndpoint, std::vector<uint8_t>>> sent;
        auto send_fn = [&](const WireEndpoint &to, const uint8_t *d, size_t n) {
            sent.emplace_back(to, std::vector<uint8_t>(d, d + n));
        };
        HostIdentity hid{};
        CHECK(generate_ephemeral_identity(hid, err));
        hid.device_id = "699999999";
        std::array<uint8_t, kP256UncompressedPubKeySize> pub{};
        std::array<uint8_t, 32> fp{};
        CHECK(extract_p256_pubkey_and_fingerprint(hid.cert_pem, pub, fp, err));
        const WireEndpoint host_src{0x7F000001u, 36880u};
        const WireEndpoint client_src{0x7F000001u, 45679u};
        SignalHostHello hello{hid.device_id, fp, pub, {host_src}};
        auto w_hello = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_hello, SignalStatus::ok, 1, 1000},
                                         encode_host_hello(hello).data(), encode_host_hello(hello).size(),
                                         keys.client_to_server);
        sig.on_datagram(host_src, w_hello.data(), w_hello.size(), 1000, send_fn);
        SignalHeader rh{};
        std::vector<uint8_t> rbody;
        CHECK(open_signal_frame(sent[0].second.data(), sent[0].second.size(), keys.server_to_client, rh, rbody));
        SignalServerChallenge ch{};
        CHECK(decode_server_challenge(rbody.data(), rbody.size(), ch));
        sent.clear();
        SignalHostRegister reg{};
        reg.device_id = hid.device_id;
        reg.cert_fingerprint = fp;
        reg.pubkey_p256 = pub;
        reg.lan_candidates = {host_src};
        reg.cookie = ch.cookie;
        CHECK(sign_host_registration(hid.key_pem, reg.device_id, fp, ch.cookie, 1100, reg.ecdsa_signature, err));
        auto w_reg = seal_signal_frame({kSignalProtocolVersion, SignalOp::host_register, SignalStatus::ok, 2, 1100},
                                       encode_host_register(reg).data(), encode_host_register(reg).size(),
                                       keys.client_to_server);
        sig.on_datagram(host_src, w_reg.data(), w_reg.size(), 1100, send_fn);
        sent.clear();
        SignalClientConnectReq req{};
        req.target_device_id = hid.device_id;
        req.force_relay = true;
        req.notify_busy = true;
        req.client_lan_candidates = {client_src};
        auto w_req = seal_signal_frame({kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 777, 1200},
                                       encode_client_connect_req(req).data(), encode_client_connect_req(req).size(),
                                       keys.client_to_server);
        sig.on_datagram(client_src, w_req.data(), w_req.size(), 1200, send_fn);
        CHECK(alloc_calls == 1);
        sent.clear();
        // Retransmit the exact same request_id=777 after 12s (>10s dedup TTL). Must NOT re-allocate!
        auto w_req_late =
            seal_signal_frame({kSignalProtocolVersion, SignalOp::client_connect_req, SignalStatus::ok, 777, 13200},
                              encode_client_connect_req(req).data(), encode_client_connect_req(req).size(),
                              keys.client_to_server);
        sig.on_datagram(client_src, w_req_late.data(), w_req_late.size(), 13200, send_fn);
        CHECK(alloc_calls == 1);
        CHECK(sent.empty());
        std::filesystem::remove_all(tmp_dir, rm_ec);
    }
}

} // namespace

int main()
{
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_rfc9443_demux_and_4b_relay_header();
    test_locator_and_server_key_lifecycle();
    test_signaling_registration_timeout();
    test_relay_bind_punch_and_slot_table();
    test_signal_aead_confidentiality_and_tamper();
    test_signaling_blackhole_ecdsa_and_collision_reassign();
    test_stun_rfc5389_and_ipv4_classification();
    test_signaling_stun_priority_over_snat_src();
    test_stun_gatherer_and_connector_flow();
    test_signaling_busy_recovery_on_dropped_followup();
    test_client_post_grant_connect_req_bounded();
    if (g_failures != 0) {
        std::printf("wan_protocol_test FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("wan_protocol_test passed\n");
    return 0;
}
