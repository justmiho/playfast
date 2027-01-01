// M2 第 5 步单元测试：
//   - 设备持久身份（硬件派生可扩展位数 ID + 8 位校验码 + 自签证书 + 原子落盘/修改）
//   - RFC 9382 SPAKE2（P-256 + TLS 通道绑定）
//   - 硬件编解码能力协商（AV1 > HEVC > H.264，无交集绝不退回软解）
//   - ngtcp2 + OpenSSL 3.6.0 完整 QUIC 控制面（RFC 9443 首字节不重叠、媒体密钥一致、丢包重传、
//     错码/ID 错/指纹错/无共同 codec/忙碌拒绝/限速/优雅关闭/HostError/主动 MITM 拦截）

#include "playfast/core.h"

#include "net/control_protocol.h"
#include "net/identity.h"
#include "net/media_packet.h"
#include "net/quic_control.h"
#include "net/spake2.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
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

// 纯内存 QUIC 线缆模拟器：校验每一个发出的 QUIC 包首字节都满足 RFC 9443（绝不落入 128..191 媒体空间）。
struct WireBus {
    std::deque<WirePacket> queue;
    uint64_t now_ns = 1'000'000'000ull; // 1 s 起点
    uint64_t total_packets = 0;
    uint64_t drop_every_n = 0; // 非 0 时每第 N 个包丢一次，测 QUIC 重传与发送队列指针稳定性

    void send(const pf::net::Endpoint &from, const pf::net::Endpoint &to, const uint8_t *data, size_t size)
    {
        ++total_packets;
        CHECK(size > 0);
        CHECK(pf::net::is_quic_packet(data, size));
        pf::net::PacketType media_type{};
        CHECK(!pf::net::classify(data, size, media_type));
        if (drop_every_n != 0 && (total_packets % drop_every_n) == 0) {
            return;
        }
        WirePacket pkt;
        pkt.from = from;
        pkt.to = to;
        pkt.data.assign(data, data + size);
        queue.push_back(std::move(pkt));
    }
};

void pump_pair(WireBus &bus, pf::net::QuicControlHost &host, const pf::net::Endpoint &host_ep,
               pf::net::QuicControlClient &client, const pf::net::Endpoint &client_ep, int max_steps = 200)
{
    auto host_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
    auto client_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
        bus.send(client_ep, to, d, n);
    };

    for (int step = 0; step < max_steps; ++step) {
        if (!bus.queue.empty()) {
            WirePacket pkt = std::move(bus.queue.front());
            bus.queue.pop_front();
            bus.now_ns += 500'000ull; // 0.5 ms 单程延迟
            if (pkt.to == host_ep) {
                host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, host_send);
            } else if (pkt.to == client_ep) {
                client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, client_send);
            }
            continue;
        }
        const auto st = client.state();
        if (st == pf::net::QuicControlClient::State::authenticated || st == pf::net::QuicControlClient::State::failed
            || st == pf::net::QuicControlClient::State::closed) {
            break;
        }
        // 丢包场景下把时钟拨到下一个 QUIC 定时器以触发 PTO 重传。
        const uint64_t next_c = client.next_expiry_ns();
        const uint64_t next_h = host.next_expiry_ns();
        const uint64_t next = (next_c < next_h) ? next_c : next_h;
        if (next == UINT64_MAX) {
            break;
        }
        if (next > bus.now_ns) {
            bus.now_ns = next;
        } else {
            bus.now_ns += 5'000'000ull;
        }
        client.tick(bus.now_ns, client_send);
        host.tick(bus.now_ns, host_send);
    }
}

void test_identity()
{
    CHECK(pf::net::is_valid_device_id("482913075"));
    CHECK(pf::net::is_valid_device_id("000000001"));
    CHECK(pf::net::is_valid_device_id("001234567890"));
    CHECK(!pf::net::is_valid_device_id("123456"));
    CHECK(!pf::net::is_valid_device_id("12345678"));
    CHECK(!pf::net::is_valid_device_id("000000000"));
    CHECK(!pf::net::is_valid_device_id("12345678a"));
    CHECK(pf::net::is_valid_access_code("Ab34Xy89"));
    CHECK(!pf::net::is_valid_access_code("1234567"));
    CHECK(!pf::net::is_valid_access_code("123456789"));
    CHECK(!pf::net::is_valid_access_code("1234-678"));

    const auto tmp_dir = std::filesystem::temp_directory_path() / "playfast_quic_control_test_id";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    pf::net::HostIdentity id1;
    std::string err;
    CHECK(pf::net::load_or_create_host_identity(tmp_dir.string(), id1, err));
    CHECK(id1.device_id.size() == 9);
    CHECK(pf::net::is_valid_device_id(id1.device_id));
    CHECK(pf::net::is_valid_access_code(id1.access_code));
    CHECK(pf::net::is_valid_cert_fingerprint(id1.cert_fingerprint));

    // 重新加载必须完全一致（除非手动修改否则一直保持不变）。
    pf::net::HostIdentity id2;
    CHECK(pf::net::load_or_create_host_identity(tmp_dir.string(), id2, err));
    CHECK(id2.device_id == id1.device_id);
    CHECK(id2.access_code == id1.access_code);
    CHECK(id2.cert_fingerprint == id1.cert_fingerprint);

    // 同一台机器在全新目录首次派生也应得出一致的默认硬件 ID。
    const auto tmp_dir2 = std::filesystem::temp_directory_path() / "playfast_quic_control_test_id2";
    std::filesystem::remove_all(tmp_dir2, ec);
    pf::net::HostIdentity id_fresh;
    CHECK(pf::net::load_or_create_host_identity(tmp_dir2.string(), id_fresh, err));
    CHECK(id_fresh.device_id == id1.device_id);
    std::filesystem::remove_all(tmp_dir2, ec);

    // 旧版 6 位 identity.conf 自动升级为 9 位 ID，同时保留原有效配对码。
    const auto tmp_dir_legacy = std::filesystem::temp_directory_path() / "playfast_quic_control_test_id_legacy";
    std::filesystem::remove_all(tmp_dir_legacy, ec);
    std::filesystem::create_directories(tmp_dir_legacy, ec);
    {
        std::ofstream out(tmp_dir_legacy / "identity.conf", std::ios::binary | std::ios::trunc);
        CHECK(out.is_open());
        if (out.is_open()) {
            out << "version=1\ndevice_id=948413\naccess_code=KEEP7788\n";
        }
    }
    pf::net::HostIdentity migrated;
    CHECK(pf::net::load_or_create_host_identity(tmp_dir_legacy.string(), migrated, err));
    CHECK(migrated.device_id.size() == 9);
    CHECK(migrated.device_id == id1.device_id);
    CHECK(migrated.access_code == "KEEP7788");
    std::filesystem::remove_all(tmp_dir_legacy, ec);

    // 手动修改校验码与扩充到 10 位带前导零的 ID（验证未来扩容兼容性），证书指纹保持不变。
    pf::net::HostIdentity updated;
    const std::string new_id = "0098765432";
    const std::string new_code = "MyCode99";
    CHECK(pf::net::update_host_identity(tmp_dir.string(), &new_id, &new_code, updated, err));
    CHECK(updated.device_id == "0098765432");
    CHECK(updated.access_code == "MyCode99");
    CHECK(updated.cert_fingerprint == id1.cert_fingerprint);

    // C API 读写核对。
    pf_host_identity c_id{};
    CHECK(pf_get_host_identity(tmp_dir.string().c_str(), &c_id) == PF_OK);
    CHECK(std::string(c_id.device_id) == "0098765432");
    CHECK(std::string(c_id.access_code) == "MyCode99");
    CHECK(std::string(c_id.cert_fingerprint) == id1.cert_fingerprint);
    CHECK(pf_set_host_identity(tmp_dir.string().c_str(), nullptr, "NewPwd42") == PF_OK);
    CHECK(pf_get_host_identity(tmp_dir.string().c_str(), &c_id) == PF_OK);
    CHECK(std::string(c_id.device_id) == "0098765432");
    CHECK(std::string(c_id.access_code) == "NewPwd42");
    CHECK(pf_set_host_identity(tmp_dir.string().c_str(), "bad", nullptr) == PF_ERR_INVALID_ARGUMENT);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_spake2()
{
    uint8_t exporter[32];
    for (size_t i = 0; i < 32; ++i) {
        exporter[i] = static_cast<uint8_t>(i * 7 + 3);
    }

    auto run_once = [&](const std::string &c_code, const std::string &h_code, const uint8_t c_exp[32],
                        const uint8_t h_exp[32], const std::string &c_id, const std::string &h_id) -> bool {
        pf::net::Spake2Session client;
        pf::net::Spake2Session host;
        uint8_t pa[33] = {};
        uint8_t pb[33] = {};
        std::string err;
        if (!client.start(pf::net::Spake2Session::Role::client, c_code, pa, err)) {
            return false;
        }
        if (!host.start(pf::net::Spake2Session::Role::host, h_code, pb, err)) {
            return false;
        }
        uint8_t c_local[32] = {};
        uint8_t c_expect[32] = {};
        uint8_t c_secret[32] = {};
        uint8_t h_local[32] = {};
        uint8_t h_expect[32] = {};
        uint8_t h_secret[32] = {};
        if (!host.finish(pa, h_exp, h_id, h_local, h_expect, h_secret, err)) {
            return false;
        }
        if (!client.finish(pb, c_exp, c_id, c_local, c_expect, c_secret, err)) {
            return false;
        }
        const bool ok1 = pf::net::Spake2Session::verify_confirm(c_expect, h_local);
        const bool ok2 = pf::net::Spake2Session::verify_confirm(h_expect, c_local);
        const bool same_secret = (std::memcmp(c_secret, h_secret, 32) == 0);
        return ok1 && ok2 && same_secret;
    };

    CHECK(run_once("AbCd1234", "AbCd1234", exporter, exporter, "654321098", "654321098"));
    CHECK(!run_once("AbCd1234", "AbCd1235", exporter, exporter, "654321098", "654321098"));

    uint8_t mitm_exporter[32];
    std::memcpy(mitm_exporter, exporter, 32);
    mitm_exporter[0] ^= 0x01;
    CHECK(!run_once("AbCd1234", "AbCd1234", exporter, mitm_exporter, "654321098", "654321098"));
    CHECK(!run_once("AbCd1234", "AbCd1234", exporter, exporter, "654321098", "654321099"));

    // 非法曲线点必须立刻拒绝。
    pf::net::Spake2Session s;
    uint8_t pub[33] = {};
    std::string err;
    CHECK(s.start(pf::net::Spake2Session::Role::host, "AbCd1234", pub, err));
    uint8_t bad_pt[33] = {};
    uint8_t l[32], e[32], sec[32];
    CHECK(!s.finish(bad_pt, exporter, "654321098", l, e, sec, err));
}

void test_codec_negotiation()
{
    using namespace pf::net;
    const uint32_t all = kCodecBitH264 | kCodecBitHevc | kCodecBitAv1;
    const uint32_t hevc_h264 = kCodecBitH264 | kCodecBitHevc;

    // 默认按 AV1 > HEVC > H.264。
    CHECK(negotiate_codec(all, all, static_cast<pf_codec>(0), static_cast<pf_codec>(0)) == PF_CODEC_AV1);
    CHECK(negotiate_codec(hevc_h264, all, static_cast<pf_codec>(0), static_cast<pf_codec>(0)) == PF_CODEC_HEVC);
    CHECK(negotiate_codec(kCodecBitH264, all, static_cast<pf_codec>(0), static_cast<pf_codec>(0)) == PF_CODEC_H264);

    // 显式指定优先于默认顺序，不兼容时必须返回 0。
    CHECK(negotiate_codec(all, all, static_cast<pf_codec>(0), PF_CODEC_H264) == PF_CODEC_H264);
    CHECK(negotiate_codec(all, all, PF_CODEC_HEVC, static_cast<pf_codec>(0)) == PF_CODEC_HEVC);
    CHECK(negotiate_codec(all, all, PF_CODEC_HEVC, PF_CODEC_H264) == static_cast<pf_codec>(0));
    CHECK(negotiate_codec(kCodecBitHevc, kCodecBitH264, static_cast<pf_codec>(0), static_cast<pf_codec>(0))
          == static_cast<pf_codec>(0));

    // M4：4:2:0 与 4:4:4 硬件能力联合协商（绝不退回软编软解）。
    const uint32_t nv_ada_enc = all | kCodecBitH264_444 | kCodecBitHevc_444;
    const uint32_t nv_dec = all | kCodecBitHevc_444; // NVDEC 仅支持 HEVC 4:4:4 硬解
    const uint32_t amd_420_only = all;

    CHECK(codec_to_bit_444(PF_CODEC_H264) == kCodecBitH264_444);
    CHECK(codec_to_bit_444(PF_CODEC_HEVC) == kCodecBitHevc_444);
    CHECK(codec_to_bit_444(PF_CODEC_AV1) == kCodecBitAv1_444);
    CHECK(format_name(PF_CODEC_HEVC, false) == "HEVC");
    CHECK(format_name(PF_CODEC_HEVC, true) == "HEVC 4:4:4");
    CHECK(codec_mask_to_string(nv_dec).find("HEVC(4:4:4)") != std::string::npos);

    // 1) 两端默认 PF_CHROMA_420：即使双方具备 HEVC 4:4:4，默认仍走 AV1 4:2:0。
    {
        const auto fmt = negotiate_stream_format(nv_ada_enc, nv_dec, static_cast<pf_codec>(0), PF_CHROMA_420,
                                                 static_cast<pf_codec>(0), PF_CHROMA_420);
        CHECK(fmt.codec == PF_CODEC_AV1);
        CHECK(!fmt.chroma_444);
    }
    // 2) 控制端请求软偏好 PF_CHROMA_444：双方具备共同硬件 4:4:4（HEVC 4:4:4）时优先启用 HEVC 4:4:4（高于 AV1 4:2:0）。
    {
        const auto fmt = negotiate_stream_format(nv_ada_enc, nv_dec, static_cast<pf_codec>(0), PF_CHROMA_420,
                                                 static_cast<pf_codec>(0), PF_CHROMA_444);
        CHECK(fmt.codec == PF_CODEC_HEVC);
        CHECK(fmt.chroma_444);
    }
    // 3) 控制端请求软偏好 PF_CHROMA_444，但被控端仅有 4:2:0 硬编（如 AMD AMF）：优雅回退到 AV1 4:2:0 硬编。
    {
        const auto fmt = negotiate_stream_format(amd_420_only, nv_dec, static_cast<pf_codec>(0), PF_CHROMA_420,
                                                 static_cast<pf_codec>(0), PF_CHROMA_444);
        CHECK(fmt.codec == PF_CODEC_AV1);
        CHECK(!fmt.chroma_444);
    }
    // 4) 任一端请求 PF_CHROMA_444_STRICT，无共同硬件 4:4:4 时必须明确拒绝（codec == 0）。
    {
        const auto fmt1 = negotiate_stream_format(amd_420_only, nv_dec, static_cast<pf_codec>(0), PF_CHROMA_420,
                                                  static_cast<pf_codec>(0), PF_CHROMA_444_STRICT);
        CHECK(fmt1.codec == static_cast<pf_codec>(0));
        CHECK(!fmt1.chroma_444);

        const auto fmt2 = negotiate_stream_format(nv_ada_enc, amd_420_only, static_cast<pf_codec>(0),
                                                  PF_CHROMA_444_STRICT, static_cast<pf_codec>(0), PF_CHROMA_420);
        CHECK(fmt2.codec == static_cast<pf_codec>(0));
        CHECK(!fmt2.chroma_444);
    }
    // 5) 被控端钉死 H.264，而控制端仅有 HEVC 4:4:4 硬解：软偏好回退到 H.264 4:2:0，严格模式拒绝。
    {
        const auto soft = negotiate_stream_format(nv_ada_enc, nv_dec, PF_CODEC_H264, PF_CHROMA_420,
                                                  static_cast<pf_codec>(0), PF_CHROMA_444);
        CHECK(soft.codec == PF_CODEC_H264);
        CHECK(!soft.chroma_444);

        const auto strict = negotiate_stream_format(nv_ada_enc, nv_dec, PF_CODEC_H264, PF_CHROMA_420,
                                                    static_cast<pf_codec>(0), PF_CHROMA_444_STRICT);
        CHECK(strict.codec == static_cast<pf_codec>(0));
    }
}

void test_view_size_and_resolution_math()
{
    using namespace pf::net;

    // 1) SetViewSize 控制帧编解码与非法半零校验。
    {
        ControlFrameDecoder dec;
        const auto f1 = encode_set_view_size(SetViewSizeMsg{1280, 720});
        const auto f2 = encode_set_view_size(SetViewSizeMsg{0, 0});
        CHECK(dec.feed(f1.data(), f1.size()));
        CHECK(dec.feed(f2.data(), f2.size()));

        DecodedControlFrame frame{};
        bool proto_err = false;
        CHECK(dec.next(frame, proto_err) && !proto_err);
        CHECK(frame.type == ControlMessageType::set_view_size);
        SetViewSizeMsg m1{};
        CHECK(decode_set_view_size(frame.payload.data(), frame.payload.size(), m1));
        CHECK(m1.width == 1280 && m1.height == 720);

        CHECK(dec.next(frame, proto_err) && !proto_err);
        SetViewSizeMsg m2{};
        CHECK(decode_set_view_size(frame.payload.data(), frame.payload.size(), m2));
        CHECK(m2.width == 0 && m2.height == 0);

        // 单边为 0 或长度不对：编码端返回空字节流，解码端遇到手工构造的坏负载也必须拒收。
        CHECK(encode_set_view_size(SetViewSizeMsg{1280, 0}).empty());
        CHECK(encode_set_view_size(SetViewSizeMsg{0, 720}).empty());
        const uint8_t raw_half_zero[8] = {0, 0, 5, 0, 0, 0, 0, 0};
        SetViewSizeMsg bad_out{};
        CHECK(!decode_set_view_size(raw_half_zero, sizeof(raw_half_zero), bad_out));
        const uint8_t short_buf[4] = {0, 0, 0, 1};
        CHECK(!decode_set_view_size(short_buf, sizeof(short_buf), bad_out));
    }

    // 2) compute_target_encode_size：物理上限封顶、等比保持、偶数对齐、0.5% DPI 误差吸附、最小边下限。
    {
        // 不限制 (0x0) -> 原生采集分辨率
        const auto native = compute_target_encode_size(2560, 1440, 0, 0);
        CHECK(native.width == 2560 && native.height == 1440);

        // 控制端视口大于被控端物理分辨率（4K 显示器全屏看 1080p 被控端）-> 严格封顶于被控端物理分辨率
        const auto capped = compute_target_encode_size(1920, 1080, 3840, 2160);
        CHECK(capped.width == 1920 && capped.height == 1080);

        // 0.5% 以内的 DPI 像素取整误差（1916x1078 看 1920x1080）-> 直接吸附原生物理分辨率避免无谓二次缩放
        const auto dpi_snap = compute_target_encode_size(1920, 1080, 1916, 1078);
        CHECK(dpi_snap.width == 1920 && dpi_snap.height == 1080);

        // 标准等比缩小（1280x720 窗口看 2560x1440 被控端）
        const auto half = compute_target_encode_size(2560, 1440, 1280, 720);
        CHECK(half.width == 1280 && half.height == 720);

        // 异形宽高比窗口（5:4 的 1280x1024 窗口看 16:9 的 1920x1080 被控端 -> 贴合宽度得 1280x720 黑边区不编码）
        const auto letterbox = compute_target_encode_size(1920, 1080, 1280, 1024);
        CHECK(letterbox.width == 1280 && letterbox.height == 720);

        // 宽扁窗口（1920x540 看 1920x1080 被控端 -> 贴合高度得 960x540 左右黑边区不编码）
        const auto pillarbox = compute_target_encode_size(1920, 1080, 1920, 540);
        CHECK(pillarbox.width == 960 && pillarbox.height == 540);

        // 奇数视口像素必须对齐到偶数且不超过视口宽高上限
        const auto odd = compute_target_encode_size(1920, 1080, 1001, 1001);
        CHECK((odd.width & 1u) == 0 && (odd.height & 1u) == 0);
        CHECK(odd.width == 1000 && odd.height == 564 && odd.width <= 1001 && odd.height <= 1001);

        // 极小窗口受硬件编码器最小短边（默认 256）保护且保持宽高比
        const auto tiny = compute_target_encode_size(1920, 1080, 120, 80);
        CHECK((tiny.width & 1u) == 0 && (tiny.height & 1u) == 0);
        CHECK(tiny.height == 256 && tiny.width >= 454 && tiny.width <= 456);
    }

    // 3) scale_bitrate_for_resolution：像素面积指数缩放与最低码率下限保护。
    {
        CHECK(scale_bitrate_for_resolution(20000, 2560, 1440, 2560, 1440) == 20000);
        // 2560x1440 -> 1280x720（面积 1/4，0.25^0.75 = 0.35355 -> ~7071 kbps）
        const uint32_t half_kbps = scale_bitrate_for_resolution(20000, 2560, 1440, 1280, 720);
        CHECK(half_kbps >= 6900 && half_kbps <= 7200);
        // 极小分辨率受 min_bitrate_kbps 托底
        CHECK(scale_bitrate_for_resolution(20000, 3840, 2160, 456, 256, 1500) == 1500);
    }

    // 4) C API 空会话参数防御。
    CHECK(pf_session_set_view_size(nullptr, 1280, 720) == PF_ERR_INVALID_ARGUMENT);
}

void test_quic_control_flows()
{
    pf::net::HostIdentity id;
    std::string err;
    CHECK(pf::net::generate_ephemeral_identity(id, err));

    const auto host_ep = make_ep(127, 0, 0, 1, 36880);
    const auto client1_ep = make_ep(127, 0, 0, 1, 41001);
    const auto client2_ep = make_ep(127, 0, 0, 1, 41002);
    const auto client3_ep = make_ep(127, 0, 0, 1, 41003);

    // 1. 正常握手 + 自动协商（AV1 > HEVC > H.264）+ 媒体密钥一致 + 忙碌拒绝 + 优雅退出立刻释放。
    {
        WireBus bus;
        pf::net::QuicControlHost host;
        pf::net::QuicHostConfig hcfg;
        hcfg.local = host_ep;
        hcfg.identity = id;
        hcfg.host_name = "Studio-Workstation";
        hcfg.host_platform = "windows";
        hcfg.host_codec_mask = pf::net::kCodecBitH264 | pf::net::kCodecBitHevc;
        hcfg.default_bitrate_kbps = 25000;
        hcfg.reference_window = 6;
        hcfg.can_recover = true;

        int auth_count = 0;
        int disc_count = 0;
        int reject_count = 0;
        pf::net::QuicHostCallbacks hcbs;
        hcbs.on_authenticated = [&](const pf::net::AuthenticatedPeer &) { ++auth_count; };
        hcbs.on_disconnected = [&](const std::string &) { ++disc_count; };
        hcbs.on_rejected = [&](const pf::net::Endpoint &, const std::string &) { ++reject_count; };
        CHECK(host.start(hcfg, hcbs, err));

        pf::net::QuicControlClient c1;
        pf::net::QuicClientConfig c1cfg;
        c1cfg.local = client1_ep;
        c1cfg.remote = host_ep;
        c1cfg.access_code = id.access_code;
        c1cfg.expected_device_id = id.device_id;
        c1cfg.expected_cert_fingerprint = id.cert_fingerprint;
        c1cfg.client_codec_mask = pf::net::kCodecBitH264 | pf::net::kCodecBitHevc | pf::net::kCodecBitAv1;
        c1cfg.media_client_id = 0x11223344u;

        auto c1_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
            bus.send(client1_ep, to, d, n);
        };
        CHECK(c1.start(c1cfg, bus.now_ns, c1_send, err));
        pump_pair(bus, host, host_ep, c1, client1_ep);

        CHECK(c1.state() == pf::net::QuicControlClient::State::authenticated);
        CHECK(host.has_active_client());
        CHECK(auth_count == 1);
        CHECK(c1.session_info().negotiated_codec == PF_CODEC_HEVC);
        CHECK(c1.session_info().host_device_id == id.device_id);
        CHECK(c1.session_info().host_name == "Studio-Workstation");
        CHECK(c1.session_info().host_platform == "windows");
        CHECK(c1.session_info().peer_cert_fingerprint == id.cert_fingerprint);
        CHECK(c1.session_info().stream_id == host.active_client()->stream_id);
        CHECK(c1.session_info().media_keys.host_to_client == host.active_client()->media_keys.host_to_client);
        CHECK(c1.session_info().media_keys.client_to_host == host.active_client()->media_keys.client_to_host);
        CHECK(c1.session_info().media_keys.host_to_client != c1.session_info().media_keys.client_to_host);

        // 第二个控制端立刻收到忙碌拒绝，且不影响 c1。
        pf::net::QuicControlClient c2;
        pf::net::QuicClientConfig c2cfg = c1cfg;
        c2cfg.local = client2_ep;
        c2cfg.media_client_id = 0x55667788u;
        auto c2_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
            bus.send(client2_ep, to, d, n);
        };
        CHECK(c2.start(c2cfg, bus.now_ns, c2_send, err));
        pump_pair(bus, host, host_ep, c2, client2_ep);
        CHECK(c2.state() == pf::net::QuicControlClient::State::failed);
        CHECK(c2.error_result() == PF_ERR_BUSY);
        CHECK(c2.auth_rejected());
        CHECK(reject_count >= 1);
        CHECK(host.has_active_client());
        CHECK(host.active_client()->media_client_id == 0x11223344u);

        // 验证已认证连接上的加密 MiniSkydive 隧道双向透传。
        std::vector<uint8_t> host_got_agent;
        std::vector<uint8_t> client_got_agent;
        {
            pf::net::QuicControlHost ahost;
            pf::net::QuicHostCallbacks ahcb;
            ahcb.on_agent_message = [&](std::vector<uint8_t> p) { host_got_agent = std::move(p); };
            CHECK(ahost.start(hcfg, std::move(ahcb), err));

            pf::net::QuicControlClient aclient;
            pf::net::QuicClientConfig accfg = c1cfg;
            accfg.on_agent_message = [&](std::vector<uint8_t> p) { client_got_agent = std::move(p); };
            auto ac_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(client1_ep, to, d, n);
            };
            CHECK(aclient.start(accfg, bus.now_ns, ac_send, err));
            pump_pair(bus, ahost, host_ep, aclient, client1_ep);
            CHECK(aclient.state() == pf::net::QuicControlClient::State::authenticated);

            const std::vector<uint8_t> up = {3, '{', '"', 'k', '"', ':', '1', '}'};
            CHECK(aclient.send_agent_message(up.data(), up.size(), bus.now_ns, ac_send));
            pump_pair(bus, ahost, host_ep, aclient, client1_ep, 20);
            CHECK(host_got_agent == up);

            const std::vector<uint8_t> down = {1, '{', '"', 'o', 'k', '"', ':', '1', '}'};
            auto ah_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(host_ep, to, d, n);
            };
            CHECK(ahost.send_agent_message(down.data(), down.size(), bus.now_ns, ah_send));
            pump_pair(bus, ahost, host_ep, aclient, client1_ep, 20);
            CHECK(client_got_agent == down);
        }

        // c1 优雅关闭：host 立刻释放控制权，c3 马上就能接上。
        c1.close(bus.now_ns, c1_send);
        pump_pair(bus, host, host_ep, c1, client1_ep, 20);
        CHECK(!host.has_active_client());
        CHECK(disc_count == 1);

        pf::net::QuicControlClient c3;
        pf::net::QuicClientConfig c3cfg = c1cfg;
        c3cfg.local = client3_ep;
        c3cfg.preferred_codec = PF_CODEC_H264;
        c3cfg.media_client_id = 0x99aabbccu;
        auto c3_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
            bus.send(client3_ep, to, d, n);
        };
        CHECK(c3.start(c3cfg, bus.now_ns, c3_send, err));
        pump_pair(bus, host, host_ep, c3, client3_ep);
        CHECK(c3.state() == pf::net::QuicControlClient::State::authenticated);
        CHECK(c3.session_info().negotiated_codec == PF_CODEC_H264);

        // Host 发生致命设备错：控制端立刻收到 PF_ERR_DEVICE。
        auto host_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
            bus.send(host_ep, to, d, n);
        };
        host.notify_host_error(PF_ERR_DEVICE, "simulated encoder crash", bus.now_ns, host_send);
        pump_pair(bus, host, host_ep, c3, client3_ep, 30);
        CHECK(c3.state() == pf::net::QuicControlClient::State::failed);
        CHECK(c3.error_result() == PF_ERR_DEVICE);
        CHECK(c3.error_message().find("simulated encoder crash") != std::string::npos);
    }

    // 2. 丢包重传测试（每 4 个 QUIC 包丢 1 个，覆盖重传和 StreamTxQueue 指针保活）。
    {
        WireBus bus;
        bus.drop_every_n = 4;
        pf::net::QuicControlHost host;
        pf::net::QuicHostConfig hcfg;
        hcfg.local = host_ep;
        hcfg.identity = id;
        hcfg.host_name = "";
        hcfg.host_platform = "macos";
        hcfg.host_codec_mask = pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
        CHECK(host.start(hcfg, {}, err));

        pf::net::QuicControlClient client;
        pf::net::QuicClientConfig ccfg;
        ccfg.local = client1_ep;
        ccfg.remote = host_ep;
        ccfg.access_code = id.access_code;
        ccfg.client_codec_mask = pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
        ccfg.media_client_id = 77;
        auto c_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
            bus.send(client1_ep, to, d, n);
        };
        CHECK(client.start(ccfg, bus.now_ns, c_send, err));
        pump_pair(bus, host, host_ep, client, client1_ep, 400);
        CHECK(client.state() == pf::net::QuicControlClient::State::authenticated);
        CHECK(client.session_info().negotiated_codec == PF_CODEC_AV1);
        CHECK(client.session_info().host_name.empty());
        CHECK(client.session_info().host_platform == "macos");
    }

    // 3. 校验码错、设备 ID 错、指纹钉扎错、无共同硬件 codec、以及连续错码触发限速。
    {
        WireBus bus;
        pf::net::QuicControlHost host;
        pf::net::QuicHostConfig hcfg;
        hcfg.local = host_ep;
        hcfg.identity = id;
        hcfg.host_name = "Studio-Workstation";
        hcfg.host_codec_mask = pf::net::kCodecBitHevc;
        CHECK(host.start(hcfg, {}, err));

        // 3a. 无共同 codec（不计入错码限速）。
        {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = client1_ep;
            cfg.remote = host_ep;
            cfg.access_code = id.access_code;
            cfg.client_codec_mask = pf::net::kCodecBitH264;
            cfg.media_client_id = 1;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(client1_ep, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, client1_ep);
            CHECK(c.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c.error_result() == PF_ERR_UNSUPPORTED);
            CHECK(c.auth_rejected());
        }

        // 3b. 证书指纹钉扎失败。
        {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = client1_ep;
            cfg.remote = host_ep;
            cfg.access_code = id.access_code;
            cfg.expected_cert_fingerprint = std::string(64, '0');
            cfg.client_codec_mask = pf::net::kCodecBitHevc;
            cfg.media_client_id = 2;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(client1_ep, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, client1_ep);
            CHECK(c.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c.error_result() == PF_ERR_AUTH);
            CHECK(c.auth_rejected());
        }

        // 3c. 设备 ID 不匹配。
        {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = client1_ep;
            cfg.remote = host_ep;
            cfg.access_code = id.access_code;
            cfg.expected_device_id = (id.device_id == "999999999") ? "888888888" : "999999999";
            cfg.client_codec_mask = pf::net::kCodecBitHevc;
            cfg.media_client_id = 3;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(client1_ep, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, client1_ep);
            CHECK(c.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c.error_result() == PF_ERR_AUTH);
            CHECK(c.auth_rejected());
        }

        // 3d. 连续 4 次错校验码（加上上面 1 次 ID 错共 5 次）触发限速。
        std::string wrong_code = id.access_code;
        wrong_code[0] = (wrong_code[0] == 'A') ? 'B' : 'A';
        for (int i = 0; i < 4; ++i) {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = make_ep(127, 0, 0, 1, static_cast<uint16_t>(42000 + i));
            cfg.remote = host_ep;
            cfg.access_code = wrong_code;
            cfg.client_codec_mask = pf::net::kCodecBitHevc;
            cfg.media_client_id = static_cast<uint32_t>(10 + i);
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(cfg.local, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, cfg.local);
            CHECK(c.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c.error_result() == PF_ERR_AUTH);
            CHECK(c.auth_rejected());
        }

        // 第 6 次就算密码正确也应被限速挡住。
        {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = make_ep(127, 0, 0, 1, 42099);
            cfg.remote = host_ep;
            cfg.access_code = id.access_code;
            cfg.client_codec_mask = pf::net::kCodecBitHevc;
            cfg.media_client_id = 99;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(cfg.local, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, cfg.local);
            CHECK(c.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c.error_result() == PF_ERR_AUTH);
            CHECK(c.error_message().find("too many") != std::string::npos);
        }

        // 拨快时钟超过 30 秒滑动窗口，正确校验码恢复放行。
        bus.now_ns += 31'000'000'000ull;
        {
            pf::net::QuicControlClient c;
            pf::net::QuicClientConfig cfg;
            cfg.local = make_ep(127, 0, 0, 1, 42100);
            cfg.remote = host_ep;
            cfg.access_code = id.access_code;
            cfg.client_codec_mask = pf::net::kCodecBitHevc;
            cfg.media_client_id = 100;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) { bus.send(cfg.local, to, d, n); };
            CHECK(c.start(cfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, c, cfg.local);
            CHECK(c.state() == pf::net::QuicControlClient::State::authenticated);
        }
    }

    // 4. M4：QUIC 控制面端到端 4:4:4 协商、4:2:0 软回退、444-strict 硬拒绝，以及 VideoFrameMeta chroma_444 标志位往返。
    {
        // 4a. 双方都具备 HEVC 4:4:4（且支持 AV1 4:2:0），控制端请求 PF_CHROMA_444 -> 协商出 HEVC 4:4:4。
        {
            WireBus bus;
            pf::net::QuicControlHost host;
            pf::net::QuicHostConfig hcfg;
            hcfg.local = host_ep;
            hcfg.identity = id;
            hcfg.host_codec_mask = pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitH264
                | pf::net::kCodecBitHevc_444 | pf::net::kCodecBitH264_444;
            CHECK(host.start(hcfg, {}, err));

            pf::net::QuicControlClient client;
            pf::net::QuicClientConfig ccfg;
            ccfg.local = client1_ep;
            ccfg.remote = host_ep;
            ccfg.access_code = id.access_code;
            ccfg.client_codec_mask =
                pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitH264 | pf::net::kCodecBitHevc_444;
            ccfg.preferred_chroma = PF_CHROMA_444;
            ccfg.media_client_id = 501;
            auto cs = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(client1_ep, to, d, n);
            };
            CHECK(client.start(ccfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, client, client1_ep);
            CHECK(client.state() == pf::net::QuicControlClient::State::authenticated);
            CHECK(client.session_info().negotiated_codec == PF_CODEC_HEVC);
            CHECK(client.session_info().negotiated_chroma_444);
            CHECK(host.has_active_client());
            CHECK(host.active_client()->negotiated_codec == PF_CODEC_HEVC);
            CHECK(host.active_client()->negotiated_chroma_444);
        }

        // 4b. 被控端仅具备 4:2:0 硬编，控制端请求软偏好 PF_CHROMA_444 -> 自动降级到 AV1 4:2:0；请求 PF_CHROMA_444_STRICT -> 拒绝。
        {
            WireBus bus;
            pf::net::QuicControlHost host;
            pf::net::QuicHostConfig hcfg;
            hcfg.local = host_ep;
            hcfg.identity = id;
            hcfg.host_codec_mask = pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitH264;
            CHECK(host.start(hcfg, {}, err));

            // 软偏好回退成功
            pf::net::QuicControlClient c_soft;
            pf::net::QuicClientConfig ccfg;
            ccfg.local = client1_ep;
            ccfg.remote = host_ep;
            ccfg.access_code = id.access_code;
            ccfg.client_codec_mask = pf::net::kCodecBitAv1 | pf::net::kCodecBitHevc | pf::net::kCodecBitHevc_444;
            ccfg.preferred_chroma = PF_CHROMA_444;
            ccfg.media_client_id = 502;
            auto cs1 = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(client1_ep, to, d, n);
            };
            CHECK(c_soft.start(ccfg, bus.now_ns, cs1, err));
            pump_pair(bus, host, host_ep, c_soft, client1_ep);
            CHECK(c_soft.state() == pf::net::QuicControlClient::State::authenticated);
            CHECK(c_soft.session_info().negotiated_codec == PF_CODEC_AV1);
            CHECK(!c_soft.session_info().negotiated_chroma_444);
            c_soft.close(bus.now_ns, cs1);
            pump_pair(bus, host, host_ep, c_soft, client1_ep, 20);
            CHECK(!host.has_active_client());

            // 严格模式明确拒绝
            pf::net::QuicControlClient c_strict;
            ccfg.local = client2_ep;
            ccfg.preferred_chroma = PF_CHROMA_444_STRICT;
            ccfg.media_client_id = 503;
            auto cs2 = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(client2_ep, to, d, n);
            };
            CHECK(c_strict.start(ccfg, bus.now_ns, cs2, err));
            pump_pair(bus, host, host_ep, c_strict, client2_ep);
            CHECK(c_strict.state() == pf::net::QuicControlClient::State::failed);
            CHECK(c_strict.error_result() == PF_ERR_UNSUPPORTED);
            CHECK(c_strict.auth_rejected());
        }

        // 4c. VideoFrameMeta chroma_444 与 recovery 标志位正交编码/解码。
        for (int mask = 0; mask < 4; ++mask) {
            pf::net::VideoFrameMeta in{};
            in.codec = static_cast<uint8_t>(PF_CODEC_HEVC);
            in.reference_window = 12;
            in.recovery = (mask & 1) != 0;
            in.chroma_444 = (mask & 2) != 0;
            in.encoded_us = 987654321ll;
            in.present_to_captured_us = 120;
            in.captured_to_converted_us = 340;
            in.converted_to_encoded_us = 2850;

            uint8_t raw[pf::net::kVideoFrameMetaSize]{};
            pf::net::write_frame_meta(in, raw);

            pf::net::VideoFrameMeta out{};
            CHECK(pf::net::read_frame_meta(raw, sizeof(raw), out));
            CHECK(out.codec == in.codec);
            CHECK(out.reference_window == in.reference_window);
            CHECK(out.recovery == in.recovery);
            CHECK(out.chroma_444 == in.chroma_444);
            CHECK(out.encoded_us == in.encoded_us);
            CHECK(out.present_to_captured_us == in.present_to_captured_us);
            CHECK(out.captured_to_converted_us == in.captured_to_converted_us);
            CHECK(out.converted_to_encoded_us == in.converted_to_encoded_us);
        }

        // 4d. 运行期画面编码格式热切换（select_format / stream_capabilities）与有效硬件掩码同步。
        {
            using namespace pf::net;
            const uint32_t full_mask = kCodecBitAv1 | kCodecBitHevc | kCodecBitH264 | kCodecBitHevc_444;
            CHECK(effective_host_codec_mask(full_mask, static_cast<pf_codec>(0), PF_CHROMA_420) == full_mask);
            CHECK(effective_host_codec_mask(full_mask, PF_CODEC_HEVC, PF_CHROMA_420)
                  == (kCodecBitHevc | kCodecBitHevc_444));
            CHECK(effective_host_codec_mask(full_mask, static_cast<pf_codec>(0), PF_CHROMA_444_STRICT)
                  == kCodecBitHevc_444);

            // 编解码往返与非法入参拒绝
            {
                SelectFormatMsg sf{PF_CODEC_H264, true};
                const auto encoded = encode_select_format(sf);
                CHECK(!encoded.empty());
                ControlFrameDecoder dec;
                CHECK(dec.feed(encoded.data(), encoded.size()));
                DecodedControlFrame frame;
                bool perr = false;
                CHECK(dec.next(frame, perr) && !perr);
                CHECK(frame.type == ControlMessageType::select_format);
                SelectFormatMsg decoded{};
                CHECK(decode_select_format(frame.payload.data(), frame.payload.size(), decoded));
                CHECK(decoded.codec == PF_CODEC_H264);
                CHECK(decoded.chroma_444);

                CHECK(encode_select_format(SelectFormatMsg{static_cast<pf_codec>(0), false}).empty());
                const uint8_t bad_fmt[] = {9, 0};
                CHECK(!decode_select_format(bad_fmt, sizeof(bad_fmt), decoded));
            }
            {
                StreamCapabilitiesMsg sc{kCodecBitHevc | kCodecBitH264 | kCodecBitHevc_444, PF_CODEC_HEVC, true};
                const auto encoded = encode_stream_capabilities(sc);
                CHECK(!encoded.empty());
                ControlFrameDecoder dec;
                CHECK(dec.feed(encoded.data(), encoded.size()));
                DecodedControlFrame frame;
                bool perr = false;
                CHECK(dec.next(frame, perr) && !perr);
                CHECK(frame.type == ControlMessageType::stream_capabilities);
                StreamCapabilitiesMsg decoded{};
                CHECK(decode_stream_capabilities(frame.payload.data(), frame.payload.size(), decoded));
                CHECK(decoded.host_codec_mask == sc.host_codec_mask);
                CHECK(decoded.active_codec == PF_CODEC_HEVC);
                CHECK(decoded.active_chroma_444);
            }

            // QUIC 控制面端到端：验证 host_codec_mask 透传、select_format 与 stream_capabilities 双向交付
            WireBus bus;
            QuicControlHost host;
            QuicHostConfig hcfg;
            hcfg.local = host_ep;
            hcfg.identity = id;
            hcfg.host_codec_mask = kCodecBitHevc | kCodecBitH264 | kCodecBitHevc_444;

            bool host_got_select = false;
            SelectFormatMsg received_select{};
            QuicHostCallbacks hcb;
            hcb.on_select_format = [&](const SelectFormatMsg &msg) {
                host_got_select = true;
                received_select = msg;
            };
            CHECK(host.start(hcfg, std::move(hcb), err));

            bool client_got_caps = false;
            StreamCapabilitiesMsg received_caps{};
            QuicControlClient client;
            QuicClientConfig ccfg;
            ccfg.local = client1_ep;
            ccfg.remote = host_ep;
            ccfg.access_code = id.access_code;
            ccfg.client_codec_mask = kCodecBitAv1 | kCodecBitHevc | kCodecBitH264 | kCodecBitHevc_444;
            ccfg.media_client_id = 510;
            ccfg.on_stream_capabilities = [&](const StreamCapabilitiesMsg &msg) {
                client_got_caps = true;
                received_caps = msg;
            };

            auto cs = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(client1_ep, to, d, n); };
            auto hs = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
            CHECK(client.start(ccfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, client, client1_ep);
            CHECK(client.state() == QuicControlClient::State::authenticated);
            CHECK(client.session_info().host_codec_mask == hcfg.host_codec_mask);
            CHECK(client.session_info().negotiated_codec == PF_CODEC_HEVC);
            CHECK(!client.session_info().negotiated_chroma_444);

            CHECK(client.send_select_format(SelectFormatMsg{PF_CODEC_HEVC, true}, bus.now_ns, cs));
            for (int step = 0; step < 50 && !bus.queue.empty(); ++step) {
                WirePacket pkt = std::move(bus.queue.front());
                bus.queue.pop_front();
                bus.now_ns += 500'000ull;
                if (pkt.to == host_ep) {
                    host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, hs);
                } else if (pkt.to == client1_ep) {
                    client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, cs);
                }
            }
            CHECK(host_got_select);
            CHECK(received_select.codec == PF_CODEC_HEVC);
            CHECK(received_select.chroma_444);

            CHECK(host.send_stream_capabilities(
                StreamCapabilitiesMsg{kCodecBitHevc | kCodecBitH264 | kCodecBitHevc_444, PF_CODEC_HEVC, true},
                bus.now_ns, hs));
            for (int step = 0; step < 50 && !bus.queue.empty(); ++step) {
                WirePacket pkt = std::move(bus.queue.front());
                bus.queue.pop_front();
                bus.now_ns += 500'000ull;
                if (pkt.to == host_ep) {
                    host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, hs);
                } else if (pkt.to == client1_ep) {
                    client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, cs);
                }
            }
            CHECK(client_got_caps);
            CHECK(received_caps.active_codec == PF_CODEC_HEVC);
            CHECK(received_caps.active_chroma_444);
            CHECK(client.session_info().negotiated_codec == PF_CODEC_HEVC);
            CHECK(client.session_info().negotiated_chroma_444);
        }

        // 5) 握手零额外 RTT 携带初始视口大小 + 运行期动态视口大小更新（send_set_view_size）。
        {
            using namespace pf::net;
            WireBus bus;
            QuicControlHost host;
            QuicHostConfig hcfg;
            hcfg.local = host_ep;
            hcfg.identity = id;
            hcfg.host_codec_mask = kCodecBitHevc | kCodecBitH264;

            std::vector<SetViewSizeMsg> received_views;
            QuicHostCallbacks hcbs;
            hcbs.on_set_view_size = [&](const SetViewSizeMsg &msg) { received_views.push_back(msg); };
            CHECK(host.start(hcfg, hcbs, err));

            QuicControlClient client;
            QuicClientConfig ccfg;
            ccfg.local = client1_ep;
            ccfg.remote = host_ep;
            ccfg.access_code = id.access_code;
            ccfg.client_codec_mask = kCodecBitHevc | kCodecBitH264;
            ccfg.initial_view_width = 1280;
            ccfg.initial_view_height = 720;
            ccfg.media_client_id = 303;

            auto cs = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(client1_ep, to, d, n); };
            auto hs = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
            CHECK(client.start(ccfg, bus.now_ns, cs, err));
            pump_pair(bus, host, host_ep, client, client1_ep);
            CHECK(client.state() == QuicControlClient::State::authenticated);
            // AuthVerify 与初始 SetViewSize 同批落入 Stream 0，认证完成即收到初始视口尺寸
            for (int step = 0; step < 30 && !bus.queue.empty(); ++step) {
                WirePacket pkt = std::move(bus.queue.front());
                bus.queue.pop_front();
                bus.now_ns += 500'000ull;
                if (pkt.to == host_ep) {
                    host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, hs);
                } else if (pkt.to == client1_ep) {
                    client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, cs);
                }
            }
            CHECK(received_views.size() == 1);
            if (!received_views.empty()) {
                CHECK(received_views[0].width == 1280 && received_views[0].height == 720);
            }

            // 单边为 0 的非法调用在发送侧即拒绝
            CHECK(!client.send_set_view_size(SetViewSizeMsg{1280, 0}, bus.now_ns, cs));

            // 运行期动态调整为 1920x1080 再恢复不限制 (0x0)
            CHECK(client.send_set_view_size(SetViewSizeMsg{1920, 1080}, bus.now_ns, cs));
            CHECK(client.send_set_view_size(SetViewSizeMsg{0, 0}, bus.now_ns, cs));
            for (int step = 0; step < 50 && !bus.queue.empty(); ++step) {
                WirePacket pkt = std::move(bus.queue.front());
                bus.queue.pop_front();
                bus.now_ns += 500'000ull;
                if (pkt.to == host_ep) {
                    host.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, hs);
                } else if (pkt.to == client1_ep) {
                    client.on_packet(pkt.from, pkt.data.data(), pkt.data.size(), bus.now_ns, cs);
                }
            }
            CHECK(received_views.size() == 3);
            if (received_views.size() == 3) {
                CHECK(received_views[1].width == 1920 && received_views[1].height == 1080);
                CHECK(received_views[2].width == 0 && received_views[2].height == 0);
            }
        }
    }

    // 控制面新增消息编解码往返校验：set_bitrate / display_modes / set_display_mode
    {
        using namespace pf::net;
        SetBitrateMsg br_in{35000, true};
        auto br_frame = encode_set_bitrate(br_in);
        CHECK(br_frame.size() > kControlFrameHeaderSize);
        SetBitrateMsg br_out{};
        CHECK(decode_set_bitrate(br_frame.data() + kControlFrameHeaderSize, br_frame.size() - kControlFrameHeaderSize,
                                 br_out));
        CHECK(br_out.bitrate_kbps == 35000 && br_out.disable_abr);
        // 超出上下界的非法码率必须拒绝
        SetBitrateMsg br_bad{100, false};
        auto br_bad_frame = encode_set_bitrate(br_bad);
        SetBitrateMsg br_bad_out{};
        CHECK(!decode_set_bitrate(br_bad_frame.data() + kControlFrameHeaderSize,
                                  br_bad_frame.size() - kControlFrameHeaderSize, br_bad_out));

        DisplayModesMsg dm_in{};
        dm_in.display_index = 0;
        dm_in.current_width = 1920;
        dm_in.current_height = 1080;
        dm_in.current_refresh_hz = 60;
        dm_in.original_width = 2560;
        dm_in.original_height = 1440;
        dm_in.modified = true;
        dm_in.modes = {{2560, 1440, 144}, {1920, 1080, 60}};
        auto dm_frame = encode_display_modes(dm_in);
        DisplayModesMsg dm_out{};
        CHECK(decode_display_modes(dm_frame.data() + kControlFrameHeaderSize, dm_frame.size() - kControlFrameHeaderSize,
                                   dm_out));
        CHECK(dm_out.modified && dm_out.original_width == 2560 && dm_out.original_height == 1440);
        CHECK(dm_out.modes.size() == 2 && dm_out.modes[0].width == 2560 && dm_out.modes[0].refresh_hz == 144);

        SetDisplayModeMsg sdm_in{1920, 1080, 120};
        auto sdm_frame = encode_set_display_mode(sdm_in);
        SetDisplayModeMsg sdm_out{};
        CHECK(decode_set_display_mode(sdm_frame.data() + kControlFrameHeaderSize,
                                      sdm_frame.size() - kControlFrameHeaderSize, sdm_out));
        CHECK(sdm_out.width == 1920 && sdm_out.height == 1080 && sdm_out.refresh_hz == 120);
        CHECK(encode_set_display_mode(SetDisplayModeMsg{1920, 0, 60}).empty());

        // 锁屏状态、解锁请求与解锁结果编解码往返校验
        auto ls_frame = encode_lock_state(LockStateMsg{true, true});
        LockStateMsg ls_out{};
        CHECK(decode_lock_state(ls_frame.data() + kControlFrameHeaderSize, ls_frame.size() - kControlFrameHeaderSize,
                                ls_out));
        CHECK(ls_out.locked && ls_out.can_unlock);

        auto ur_frame = encode_unlock_request(UnlockRequestMsg{PF_UNLOCK_PIN, false, "123456", 99u});
        UnlockRequestMsg ur_out{};
        CHECK(decode_unlock_request(ur_frame.data() + kControlFrameHeaderSize,
                                    ur_frame.size() - kControlFrameHeaderSize, ur_out));
        CHECK(ur_out.kind == PF_UNLOCK_PIN && !ur_out.send_sas && ur_out.secret_utf8 == "123456"
              && ur_out.request_id == 99u);
        CHECK(encode_unlock_request(UnlockRequestMsg{PF_UNLOCK_PASSWORD, false, "", 0u}).empty());

        auto ures_frame = encode_unlock_result(UnlockResultMsg{PF_UNLOCK_STATUS_OK, "unlocked", 99u});
        UnlockResultMsg ures_out{};
        CHECK(decode_unlock_result(ures_frame.data() + kControlFrameHeaderSize,
                                   ures_frame.size() - kControlFrameHeaderSize, ures_out));
        CHECK(ures_out.status == PF_UNLOCK_STATUS_OK && ures_out.detail == "unlocked" && ures_out.request_id == 99u);

        // 前向兼容性校验：末尾追加未知扩展字节仍可正常解码（不因严格 at_end 报错）
        auto append_ext = [](const std::vector<uint8_t> &frame) {
            std::vector<uint8_t> p(frame.begin() + kControlFrameHeaderSize, frame.end());
            p.push_back(0xDEu);
            p.push_back(0xADu);
            p.push_back(0xBEu);
            p.push_back(0xEFu);
            return p;
        };
        {
            const auto ext_br = append_ext(br_frame);
            SetBitrateMsg o{};
            CHECK(decode_set_bitrate(ext_br.data(), ext_br.size(), o));
            CHECK(o.bitrate_kbps == 35000 && o.disable_abr);
            const auto ext_dm = append_ext(dm_frame);
            DisplayModesMsg dm_o{};
            CHECK(decode_display_modes(ext_dm.data(), ext_dm.size(), dm_o));
            CHECK(dm_o.modes.size() == 2);
            const auto ext_sdm = append_ext(sdm_frame);
            SetDisplayModeMsg sdm_o{};
            CHECK(decode_set_display_mode(ext_sdm.data(), ext_sdm.size(), sdm_o));
            CHECK(sdm_o.width == 1920 && sdm_o.height == 1080 && sdm_o.refresh_hz == 120);
            const auto ext_ls = append_ext(ls_frame);
            LockStateMsg ls_o{};
            CHECK(decode_lock_state(ext_ls.data(), ext_ls.size(), ls_o));
            CHECK(ls_o.locked && ls_o.can_unlock);
            const auto ext_ur = append_ext(ur_frame);
            UnlockRequestMsg ur_o{};
            CHECK(decode_unlock_request(ext_ur.data(), ext_ur.size(), ur_o));
            CHECK(ur_o.secret_utf8 == "123456" && ur_o.request_id == 99u);
            const auto ext_ures = append_ext(ures_frame);
            UnlockResultMsg ures_o{};
            CHECK(decode_unlock_result(ext_ures.data(), ext_ures.size(), ures_o));
            CHECK(ures_o.status == PF_UNLOCK_STATUS_OK && ures_o.request_id == 99u);
        }

        // 负例校验：截断帧、非法枚举、0x0 分辨率、超长凭据均须拒绝
        {
            SetBitrateMsg br_t{};
            CHECK(!decode_set_bitrate(br_frame.data() + kControlFrameHeaderSize, 3, br_t));
            DisplayModesMsg dm_t{};
            CHECK(!decode_display_modes(dm_frame.data() + kControlFrameHeaderSize, 8, dm_t));
            const std::vector<uint8_t> dm_zero_item = {
                0, 0, 0, 0, 0, 0, 7, 128, 0, 0, 4, 56, 0, 0, 0, 60,
                0, 0, 7, 128, 0, 0, 4, 56, 0, 0, 1,
                0, 0, 0, 0, 0, 0, 4, 56, 0, 0, 0, 60,
            };
            CHECK(!decode_display_modes(dm_zero_item.data(), dm_zero_item.size(), dm_t));
            SetDisplayModeMsg sdm_t{};
            const uint8_t sdm_bad[] = {0, 0, 7, 128, 0, 0, 0, 0, 0, 0, 0, 60};
            CHECK(!decode_set_display_mode(sdm_bad, sizeof(sdm_bad), sdm_t));
            LockStateMsg ls_t{};
            const uint8_t ls_bad[] = {2, 1};
            CHECK(!decode_lock_state(ls_bad, sizeof(ls_bad), ls_t));
            UnlockRequestMsg ur_t{};
            const uint8_t ur_bad_kind[] = {9, 0, 0, 1, 'x'};
            CHECK(!decode_unlock_request(ur_bad_kind, sizeof(ur_bad_kind), ur_t));
            const uint8_t ur_overlong[] = {0, 0, 0, static_cast<uint8_t>(PF_MAX_UNLOCK_SECRET_BYTES + 1)};
            CHECK(!decode_unlock_request(ur_overlong, sizeof(ur_overlong), ur_t));
            UnlockResultMsg ures_t{};
            const uint8_t ures_bad_status[] = {99, 0, 0};
            CHECK(!decode_unlock_result(ures_bad_status, sizeof(ures_bad_status), ures_t));
        }

        // 完整 QuicControlClient <-> QuicControlHost 端到端控制消息分发（含 Unlock request_id 回传）
        {
            WireBus bus;
            pf::net::QuicControlHost dhost;
            pf::net::QuicHostConfig dhcfg;
            dhcfg.local = host_ep;
            dhcfg.identity = id;
            dhcfg.host_name = "Dispatch-Host";
            dhcfg.host_platform = "windows";
            dhcfg.host_codec_mask = pf::net::kCodecBitH264;

            SetBitrateMsg got_br{};
            SetDisplayModeMsg got_sdm{};
            UnlockRequestMsg got_ur{};
            bool br_seen = false;
            bool sdm_seen = false;
            bool ur_seen = false;

            pf::net::QuicHostCallbacks dhcbs;
            dhcbs.on_set_bitrate = [&](const SetBitrateMsg &m) {
                got_br = m;
                br_seen = true;
            };
            dhcbs.on_set_display_mode = [&](const SetDisplayModeMsg &m) {
                got_sdm = m;
                sdm_seen = true;
            };
            dhcbs.on_unlock_request = [&](UnlockRequestMsg m) {
                got_ur = std::move(m);
                ur_seen = true;
            };
            CHECK(dhost.start(dhcfg, std::move(dhcbs), err));

            DisplayModesMsg got_dm{};
            LockStateMsg got_ls{};
            UnlockResultMsg got_ures{};
            bool dm_seen = false;
            bool ls_seen = false;
            bool ures_seen = false;

            pf::net::QuicControlClient dclient;
            pf::net::QuicClientConfig dccfg;
            dccfg.local = client1_ep;
            dccfg.remote = host_ep;
            dccfg.access_code = id.access_code;
            dccfg.client_codec_mask = pf::net::kCodecBitH264;
            dccfg.media_client_id = 0x55667788u;
            dccfg.on_display_modes = [&](const DisplayModesMsg &m) {
                got_dm = m;
                dm_seen = true;
            };
            dccfg.on_lock_state = [&](const LockStateMsg &m) {
                got_ls = m;
                ls_seen = true;
            };
            dccfg.on_unlock_result = [&](const UnlockResultMsg &m) {
                got_ures = m;
                ures_seen = true;
            };
            auto dc_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(client1_ep, to, d, n);
            };
            auto dh_send = [&](const pf::net::Endpoint &to, const uint8_t *d, size_t n) {
                bus.send(host_ep, to, d, n);
            };
            CHECK(dclient.start(dccfg, bus.now_ns, dc_send, err));
            pump_pair(bus, dhost, host_ep, dclient, client1_ep);
            CHECK(dclient.state() == pf::net::QuicControlClient::State::authenticated);

            CHECK(dclient.send_set_bitrate(SetBitrateMsg{18000, true}, bus.now_ns, dc_send));
            CHECK(dclient.send_set_display_mode(SetDisplayModeMsg{1920, 1080, 120}, bus.now_ns, dc_send));
            CHECK(dclient.send_unlock_request(UnlockRequestMsg{PF_UNLOCK_PIN, true, "654321", 4242u}, bus.now_ns,
                                              dc_send));
            CHECK(dhost.send_display_modes(dm_in, bus.now_ns, dh_send));
            CHECK(dhost.send_lock_state(LockStateMsg{true, true}, bus.now_ns, dh_send));
            CHECK(dhost.send_unlock_result(UnlockResultMsg{PF_UNLOCK_STATUS_OK, "ok", 4242u}, bus.now_ns, dh_send));
            pump_pair(bus, dhost, host_ep, dclient, client1_ep, 30);

            CHECK(br_seen && got_br.bitrate_kbps == 18000 && got_br.disable_abr);
            CHECK(sdm_seen && got_sdm.width == 1920 && got_sdm.height == 1080 && got_sdm.refresh_hz == 120);
            CHECK(ur_seen && got_ur.kind == PF_UNLOCK_PIN && got_ur.send_sas && got_ur.secret_utf8 == "654321"
                  && got_ur.request_id == 4242u);
            CHECK(dm_seen && got_dm.modified && got_dm.modes.size() == 2);
            CHECK(ls_seen && got_ls.locked && got_ls.can_unlock);
            CHECK(ures_seen && got_ures.status == PF_UNLOCK_STATUS_OK && got_ures.request_id == 4242u);
        }
    }
}

void test_privacy_manifest_and_bulk_streams()
{
    using namespace pf::net;

    // 1. 相对路径防穿越安全校验
    CHECK(is_safe_relative_transfer_path("screenshot.png"));
    CHECK(is_safe_relative_transfer_path("ProjectA/docs/readme.md"));
    CHECK(!is_safe_relative_transfer_path(""));
    CHECK(!is_safe_relative_transfer_path("../secret.txt"));
    CHECK(!is_safe_relative_transfer_path("a/../b.txt"));
    CHECK(!is_safe_relative_transfer_path("./a.txt"));
    CHECK(!is_safe_relative_transfer_path("/abs/path.txt"));
    CHECK(!is_safe_relative_transfer_path("trailing/"));
    CHECK(!is_safe_relative_transfer_path("C:/Windows/win.ini"));
    CHECK(!is_safe_relative_transfer_path("bad*name.txt"));

    // 2. 隐私屏与虚拟文件剪贴板控制帧编解码
    {
        ControlFrameDecoder dec;
        const auto f1 = encode_set_privacy_screen(SetPrivacyScreenMsg{true});
        const auto f2 = encode_privacy_state(PrivacyStateMsg{true, false});
        FileClipboardManifestMsg man_in{};
        man_in.manifest_id = 0x1122334455667788ull;
        man_in.entries.push_back(FileManifestEntry{true, 0, 1735689600ull, "FolderA"});
        man_in.entries.push_back(FileManifestEntry{false, 1048576ull, 1735689601ull, "FolderA/video.mp4"});
        const auto f3 = encode_file_clipboard_manifest(man_in);
        const auto f4 = encode_file_pull_request(FilePullRequestMsg{99ull, man_in.manifest_id, 1u});
        CHECK(!f1.empty() && !f2.empty() && !f3.empty() && !f4.empty());
        CHECK(dec.feed(f1.data(), f1.size()));
        CHECK(dec.feed(f2.data(), f2.size()));
        CHECK(dec.feed(f3.data(), f3.size()));
        CHECK(dec.feed(f4.data(), f4.size()));

        DecodedControlFrame frame;
        bool perr = false;
        SetPrivacyScreenMsg sps{};
        CHECK(dec.next(frame, perr) && !perr && frame.type == ControlMessageType::set_privacy_screen);
        CHECK(decode_set_privacy_screen(frame.payload.data(), frame.payload.size(), sps) && sps.enabled);

        PrivacyStateMsg pst{};
        CHECK(dec.next(frame, perr) && !perr && frame.type == ControlMessageType::privacy_state);
        CHECK(decode_privacy_state(frame.payload.data(), frame.payload.size(), pst) && pst.supported && !pst.enabled);

        FileClipboardManifestMsg man_out{};
        CHECK(dec.next(frame, perr) && !perr && frame.type == ControlMessageType::file_clipboard_manifest);
        CHECK(decode_file_clipboard_manifest(frame.payload.data(), frame.payload.size(), man_out));
        CHECK(man_out.manifest_id == man_in.manifest_id && man_out.entries.size() == 2);
        CHECK(man_out.entries[0].is_dir && man_out.entries[0].rel_path_utf8 == "FolderA");
        CHECK(!man_out.entries[1].is_dir && man_out.entries[1].size_bytes == 1048576ull
              && man_out.entries[1].rel_path_utf8 == "FolderA/video.mp4");

        FilePullRequestMsg preq{};
        CHECK(dec.next(frame, perr) && !perr && frame.type == ControlMessageType::file_pull_request);
        CHECK(decode_file_pull_request(frame.payload.data(), frame.payload.size(), preq));
        CHECK(preq.request_id == 99ull && preq.manifest_id == man_in.manifest_id && preq.entry_index == 1u);
    }

    // 3. InboundBulkStreamDemux：逐字节拆包首部 + 64 KiB 首包粘包净荷无损还原
    {
        InboundBulkStreamDemux demux;
        BulkStreamHeader drop_in{};
        drop_in.kind = BulkStreamKind::dropped_file;
        drop_in.batch_id = 7;
        drop_in.file_index = 0;
        drop_in.batch_total_files = 1;
        drop_in.total_batch_bytes = 32768;
        drop_in.payload_bytes = 32768;
        drop_in.mtime_unix_sec = 1735689600ull;
        drop_in.is_dir = false;
        drop_in.rel_path_utf8 = "DropDir/sample.bin";
        std::vector<uint8_t> wire = encode_bulk_dropped_file_header(drop_in);
        CHECK(!wire.empty());
        std::vector<uint8_t> body(32768);
        for (size_t i = 0; i < body.size(); ++i) {
            body[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
        }
        wire.insert(wire.end(), body.begin(), body.end());

        // 3a) 单次 32 KiB+ 首部粘包直投
        BulkStreamHeader got_hdr{};
        std::vector<uint8_t> got_body;
        bool got_fin = false;
        demux.on_data(
            2, wire.data(), wire.size(), true,
            [&](int64_t, const BulkStreamHeader &h) {
                got_hdr = h;
                return true;
            },
            [&](int64_t, const BulkStreamHeader &, const uint8_t *d, size_t n, bool fin) {
                if (n > 0 && d != nullptr) {
                    got_body.insert(got_body.end(), d, d + n);
                }
                if (fin) {
                    got_fin = true;
                }
            });
        CHECK(got_fin && got_hdr.rel_path_utf8 == "DropDir/sample.bin" && got_body == body);

        // 3b) 前 19 字节逐字节拆包，随后一把推完剩余首部 + 全部 32 KiB 正文
        got_hdr = {};
        got_body.clear();
        got_fin = false;
        for (size_t i = 0; i < 19; ++i) {
            demux.on_data(
                6, wire.data() + i, 1, false,
                [&](int64_t, const BulkStreamHeader &h) {
                    got_hdr = h;
                    return true;
                },
                [&](int64_t, const BulkStreamHeader &, const uint8_t *d, size_t n, bool fin) {
                    if (n > 0 && d != nullptr) {
                        got_body.insert(got_body.end(), d, d + n);
                    }
                    if (fin) {
                        got_fin = true;
                    }
                });
        }
        demux.on_data(
            6, wire.data() + 19, wire.size() - 19, true,
            [&](int64_t, const BulkStreamHeader &h) {
                got_hdr = h;
                return true;
            },
            [&](int64_t, const BulkStreamHeader &, const uint8_t *d, size_t n, bool fin) {
                if (n > 0 && d != nullptr) {
                    got_body.insert(got_body.end(), d, d + n);
                }
                if (fin) {
                    got_fin = true;
                }
            });
        CHECK(got_fin && got_hdr.batch_id == 7 && got_body == body);
    }

    // 4. QUIC 控制面端到端：隐私屏消息 + 超过 initial_max_streams_uni (24 条) 单向大容量流并发/续额与 256 KiB 图片传输
    {
        std::string err;
        HostIdentity id;
        CHECK(generate_ephemeral_identity(id, err));
        Endpoint host_ep{}, client_ep{};
        CHECK(resolve("127.0.0.1", 36910, host_ep, err));
        CHECK(resolve("127.0.0.1", 51010, client_ep, err));

        WireBus bus;
        QuicControlHost host;
        QuicHostConfig hcfg;
        hcfg.local = host_ep;
        hcfg.identity = id;
        hcfg.host_codec_mask = kCodecBitHevc | kCodecBitH264;

        bool host_priv_req_seen = false;
        bool host_priv_req_val = false;
        InboundBulkStreamDemux host_demux;
        uint32_t host_files_completed = 0;
        uint64_t host_bytes_completed = 0;

        QuicHostCallbacks hcb;
        hcb.on_set_privacy_screen = [&](const SetPrivacyScreenMsg &m) {
            host_priv_req_seen = true;
            host_priv_req_val = m.enabled;
        };
        hcb.on_bulk_stream_data = [&](int64_t sid, const uint8_t *d, size_t n, bool fin) {
            host_demux.on_data(
                sid, d, n, fin,
                [](int64_t, const BulkStreamHeader &) { return true; },
                [&](int64_t, const BulkStreamHeader &, const uint8_t *, size_t chunk_len, bool is_fin) {
                    host_bytes_completed += chunk_len;
                    if (is_fin) {
                        ++host_files_completed;
                    }
                });
        };
        CHECK(host.start(hcfg, std::move(hcb), err));

        bool client_priv_state_seen = false;
        PrivacyStateMsg client_priv_state{};
        InboundBulkStreamDemux client_demux;
        std::vector<uint8_t> client_rx_png;
        bool client_png_done = false;

        QuicControlClient client;
        QuicClientConfig ccfg;
        ccfg.local = client_ep;
        ccfg.remote = host_ep;
        ccfg.access_code = id.access_code;
        ccfg.client_codec_mask = kCodecBitHevc;
        ccfg.media_client_id = 0x77889900u;
        ccfg.on_privacy_state = [&](const PrivacyStateMsg &m) {
            client_priv_state_seen = true;
            client_priv_state = m;
        };
        ccfg.on_bulk_stream_data = [&](int64_t sid, const uint8_t *d, size_t n, bool fin) {
            client_demux.on_data(
                sid, d, n, fin,
                [](int64_t, const BulkStreamHeader &h) { return h.kind == BulkStreamKind::clipboard_png; },
                [&](int64_t, const BulkStreamHeader &, const uint8_t *chunk, size_t chunk_len, bool is_fin) {
                    if (chunk_len > 0 && chunk != nullptr) {
                        client_rx_png.insert(client_rx_png.end(), chunk, chunk + chunk_len);
                    }
                    if (is_fin) {
                        client_png_done = true;
                    }
                });
        };

        auto c_send = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(client_ep, to, d, n); };
        auto h_send = [&](const Endpoint &to, const uint8_t *d, size_t n) { bus.send(host_ep, to, d, n); };
        CHECK(client.start(ccfg, bus.now_ns, c_send, err));
        pump_pair(bus, host, host_ep, client, client_ep);
        CHECK(client.state() == QuicControlClient::State::authenticated);

        // Host -> Client 发一条 256 KiB PNG 图片单向流，同时 Client -> Host 连续发 24 个拖拽文件单向流（超过 16 并发配额验证自动续额）
        std::vector<uint8_t> png_src(256 * 1024);
        for (size_t i = 0; i < png_src.size(); ++i) {
            png_src[i] = static_cast<uint8_t>((i * 13u + 3u) & 0xFFu);
        }
        {
            std::vector<uint8_t> wire_png = encode_bulk_clipboard_png_header(png_src.size());
            wire_png.insert(wire_png.end(), png_src.begin(), png_src.end());
            size_t off = 0;
            const int64_t hsid = host.open_bulk_uni_stream(
                [wire_png = std::move(wire_png), off](std::vector<uint8_t> &chunk, bool &eof) mutable -> bool {
                    const size_t take = std::min<size_t>(32768, wire_png.size() - off);
                    chunk.assign(wire_png.begin() + static_cast<std::ptrdiff_t>(off),
                                 wire_png.begin() + static_cast<std::ptrdiff_t>(off + take));
                    off += take;
                    eof = (off >= wire_png.size());
                    return true;
                },
                bus.now_ns, h_send);
            CHECK(hsid >= 0);
        }

        CHECK(client.send_set_privacy_screen(SetPrivacyScreenMsg{true}, bus.now_ns, c_send));
        CHECK(host.send_privacy_state(PrivacyStateMsg{true, true}, bus.now_ns, h_send));

        constexpr uint32_t kTotalDropStreams = 24;
        constexpr size_t kEachFileBytes = 8192;
        uint32_t opened_count = 0;
        bool saw_concurrency_cap = false;
        for (int round = 0; round < 300 && (host_files_completed < kTotalDropStreams || !client_png_done); ++round) {
            while (opened_count < kTotalDropStreams && client.can_open_bulk_uni_stream()) {
                BulkStreamHeader dh{};
                dh.kind = BulkStreamKind::dropped_file;
                dh.batch_id = 1;
                dh.file_index = opened_count;
                dh.batch_total_files = kTotalDropStreams;
                dh.total_batch_bytes = static_cast<uint64_t>(kTotalDropStreams) * kEachFileBytes;
                dh.payload_bytes = kEachFileBytes;
                dh.mtime_unix_sec = 1735689600ull;
                dh.is_dir = false;
                dh.rel_path_utf8 = "batch/file_" + std::to_string(opened_count) + ".dat";
                std::vector<uint8_t> wire = encode_bulk_dropped_file_header(dh);
                wire.resize(wire.size() + kEachFileBytes, static_cast<uint8_t>(opened_count));
                // 偶数号流模拟“最后一次单独拉出 0 字节 + eof=true”，端到端覆盖独立 0 字节 FIN 帧分支。
                const bool split_eof = ((opened_count & 1u) == 0u);
                int step = 0;
                const int64_t sid = client.open_bulk_uni_stream(
                    [wire = std::move(wire), split_eof, step](std::vector<uint8_t> &chunk, bool &eof) mutable -> bool {
                        if (step == 0) {
                            ++step;
                            chunk = std::move(wire);
                            eof = !split_eof;
                            return true;
                        }
                        if (step == 1) {
                            ++step;
                            chunk.clear();
                            eof = false; // 让 flush_conn 先把数据发走，下轮再单独发 0 字节 FIN
                            return true;
                        }
                        chunk.clear();
                        eof = true;
                        return true;
                    },
                    bus.now_ns, c_send);
                if (sid < 0) {
                    break; // 等待已有流收尾触发 stream_close_cb -> MAX_STREAMS 续额
                }
                ++opened_count;
            }
            if (opened_count < kTotalDropStreams && !client.can_open_bulk_uni_stream()) {
                saw_concurrency_cap = true;
            }
            pump_pair(bus, host, host_ep, client, client_ep, 8);
        }

        CHECK(host_priv_req_seen && host_priv_req_val);
        CHECK(client_priv_state_seen && client_priv_state.supported && client_priv_state.enabled);
        CHECK(saw_concurrency_cap);
        CHECK(opened_count == kTotalDropStreams);
        CHECK(host_files_completed == kTotalDropStreams);
        CHECK(host_bytes_completed == static_cast<uint64_t>(kTotalDropStreams) * kEachFileBytes);
        CHECK(client_png_done && client_rx_png == png_src);
    }
}

} // namespace

int main()
{
    std::fprintf(stderr, "[1/6] test_identity\n");
    std::fflush(stderr);
    test_identity();
    std::fprintf(stderr, "[2/6] test_spake2\n");
    std::fflush(stderr);
    test_spake2();
    std::fprintf(stderr, "[3/6] test_codec_negotiation\n");
    std::fflush(stderr);
    test_codec_negotiation();
    std::fprintf(stderr, "[4/6] test_view_size_and_resolution_math\n");
    std::fflush(stderr);
    test_view_size_and_resolution_math();
    std::fprintf(stderr, "[5/6] test_quic_control_flows\n");
    std::fflush(stderr);
    test_quic_control_flows();
    std::fprintf(stderr, "[6/6] test_privacy_manifest_and_bulk_streams\n");
    std::fflush(stderr);
    test_privacy_manifest_and_bulk_streams();

    if (g_failures == 0) {
        std::printf("quic_control_test: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "quic_control_test: %d check(s) failed\n", g_failures);
    return 1;
}
