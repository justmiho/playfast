// M3 第 2 步：音频通道单元测试 + AES-256-GCM 加密流水线 + Windows WASAPI/双端端到端烟雾测试。

#include "net/audio_channel.h"
#include "net/media_crypto.h"
#include "net/media_packet.h"
#include "playfast/core.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include "win/wasapi_capture.h"
#  include <d3d11.h>
#  include <wrl/client.h>
#endif

namespace {

int failures = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__);     \
            ++failures;                                                                  \
            return;                                                                      \
        }                                                                                \
    } while (0)

constexpr double kPi = 3.14159265358979323846;

void fill_stereo_tone(float *pcm, uint32_t frame_index, double freq_l, double freq_r, float amp = 0.4f)
{
    const uint64_t base_sample = static_cast<uint64_t>(frame_index) * pf::net::kAudioFrameSamples;
    for (uint32_t i = 0; i < pf::net::kAudioFrameSamples; ++i) {
        const double t = static_cast<double>(base_sample + i) / static_cast<double>(pf::net::kAudioSampleRate);
        pcm[static_cast<size_t>(i) * 2] = static_cast<float>(amp * std::sin(2.0 * kPi * freq_l * t));
        pcm[static_cast<size_t>(i) * 2 + 1] = static_cast<float>(amp * std::sin(2.0 * kPi * freq_r * t));
    }
}

double dft_magnitude(const std::vector<float> &interleaved, uint32_t channel, size_t start_frame, size_t num_frames,
                     double freq_hz)
{
    double re = 0.0;
    double im = 0.0;
    const double step = 2.0 * kPi * freq_hz / static_cast<double>(pf::net::kAudioSampleRate);
    for (size_t i = 0; i < num_frames; ++i) {
        const double sample = interleaved[(start_frame + i) * 2 + channel];
        const double phase = step * static_cast<double>(i);
        re += sample * std::cos(phase);
        im -= sample * std::sin(phase);
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(num_frames);
}

// 1. 音频包序列化 / 解析往返、PacketType::audio 分类与非法包拒绝。
void test_wire_format_and_validation()
{
    const uint8_t cur_payload[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    const uint8_t prev_payload[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    uint8_t buf[pf::net::kMaxAudioPacketSize]{};

    // 携带冗余 + discontinuous
    const size_t n1 = pf::net::write_audio_packet(42, 123456789LL, true, cur_payload, sizeof(cur_payload),
                                                  prev_payload, sizeof(prev_payload), buf, sizeof(buf));
    CHECK(n1 == pf::net::kAudioPacketHeaderSize + sizeof(cur_payload) + sizeof(prev_payload));

    pf::net::PacketType type{};
    CHECK(pf::net::classify(buf, n1, type));
    CHECK(type == pf::net::PacketType::audio);

    pf::net::AudioPacketView view{};
    CHECK(pf::net::parse_audio_packet(buf, n1, view));
    CHECK(view.sequence == 42u);
    CHECK(view.capture_time_us == 123456789LL);
    CHECK((view.flags & pf::net::kAudioFlagHasPrev) != 0);
    CHECK((view.flags & pf::net::kAudioFlagDiscontinuous) != 0);
    CHECK(view.payload_size == sizeof(cur_payload));
    CHECK(std::memcmp(view.payload, cur_payload, sizeof(cur_payload)) == 0);
    CHECK(view.prev_payload_size == sizeof(prev_payload));
    CHECK(std::memcmp(view.prev_payload, prev_payload, sizeof(prev_payload)) == 0);

    // 不携带冗余
    const size_t n2 = pf::net::write_audio_packet(43, 123466789LL, false, cur_payload, sizeof(cur_payload), nullptr, 0,
                                                  buf, sizeof(buf));
    CHECK(n2 == pf::net::kAudioPacketHeaderSize + sizeof(cur_payload));
    CHECK(pf::net::parse_audio_packet(buf, n2, view));
    CHECK(view.flags == 0);
    CHECK(view.prev_payload == nullptr && view.prev_payload_size == 0);

    // 边界与畸形包拒绝
    CHECK(pf::net::write_audio_packet(1, 0, false, cur_payload, 0, nullptr, 0, buf, sizeof(buf)) == 0);
    CHECK(pf::net::write_audio_packet(1, 0, false, cur_payload, pf::net::kMaxAudioPayload + 1, nullptr, 0, buf,
                                      sizeof(buf))
          == 0);
    CHECK(pf::net::write_audio_packet(1, 0, false, cur_payload, sizeof(cur_payload), nullptr, 0, buf, 10) == 0);

    CHECK(!pf::net::parse_audio_packet(buf, pf::net::kAudioPacketHeaderSize - 1, view));
    CHECK(!pf::net::parse_audio_packet(buf, n2 - 1, view)); // 截断
    buf[0] = 0x81;                                          // 错包类型
    CHECK(!pf::net::parse_audio_packet(buf, n2, view));
    buf[0] = static_cast<uint8_t>(0x80u | static_cast<uint8_t>(pf::net::PacketType::audio));
    buf[1] = pf::net::kAudioFlagHasPrev; // 宣称有冗余但 prev_payload_size == 0
    CHECK(!pf::net::parse_audio_packet(buf, n2, view));
}

// 2. Opus 端到端往返编码/解码 + 非 480 对齐块拼接读取 + 左右声道主频保真度验证。
void test_opus_roundtrip_and_non_aligned_reads()
{
    pf::net::AudioEncoder encoder;
    pf::net::AudioReceiver receiver;
    std::string error;
    CHECK(encoder.init(pf::net::kAudioDefaultBitrateBps, error));
    CHECK(receiver.init(error));
    receiver.set_target_jitter_frames(2);

    std::array<float, pf::net::kAudioFrameFloats> pcm_in{};
    uint8_t packet[pf::net::kMaxAudioPacketSize]{};
    std::vector<float> pcm_out;

    constexpr uint32_t kTotalFrames = 40; // 400 ms
    const std::array<uint32_t, 4> chunk_sizes = {137, 512, 256, 311};
    size_t chunk_idx = 0;

    for (uint32_t seq = 0; seq < kTotalFrames; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 440.0, 880.0);
        const size_t pkt_len = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000,
                                                     seq == 0, true, packet, sizeof(packet));
        CHECK(pkt_len > pf::net::kAudioPacketHeaderSize);
        CHECK(receiver.on_packet(packet, pkt_len));

        // 起播前（仅喂了第 0 帧，未到 target=2）必须返回 0
        if (seq == 0) {
            std::array<float, 64 * 2> probe{};
            CHECK(receiver.read_pcm(probe.data(), 64) == 0);
            continue;
        }

        // 按非对齐长度拉取 480 帧
        uint32_t remaining = pf::net::kAudioFrameSamples;
        while (remaining > 0) {
            const uint32_t want = std::min(remaining, chunk_sizes[chunk_idx++ % chunk_sizes.size()]);
            const size_t old_size = pcm_out.size();
            pcm_out.resize(old_size + static_cast<size_t>(want) * 2);
            const uint32_t got = receiver.read_pcm(pcm_out.data() + old_size, want);
            CHECK(got == want);
            remaining -= got;
        }
    }

    // 排干缓冲中剩余的 1 帧
    std::array<float, pf::net::kAudioFrameFloats> tail{};
    CHECK(receiver.read_pcm(tail.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    pcm_out.insert(pcm_out.end(), tail.begin(), tail.end());

    const pf::net::AudioReceiverStats st = receiver.stats();
    CHECK(st.packets_received == kTotalFrames);
    CHECK(st.frames_decoded == kTotalFrames);
    CHECK(st.frames_plc == 0);

    // 跳过前 5 帧 Opus 编码器预热/淡入，取 200 ms（9600 帧）检查左右声道主频能量
    const size_t total_out_frames = pcm_out.size() / 2;
    CHECK(total_out_frames == static_cast<size_t>(kTotalFrames) * pf::net::kAudioFrameSamples);
    const size_t start = 5 * pf::net::kAudioFrameSamples;
    const size_t window = 20 * pf::net::kAudioFrameSamples;

    const double l_440 = dft_magnitude(pcm_out, 0, start, window, 440.0);
    const double l_880 = dft_magnitude(pcm_out, 0, start, window, 880.0);
    const double r_440 = dft_magnitude(pcm_out, 1, start, window, 440.0);
    const double r_880 = dft_magnitude(pcm_out, 1, start, window, 880.0);
    CHECK(l_440 > 0.25 && l_440 > l_880 * 5.0);
    CHECK(r_880 > 0.25 && r_880 > r_440 * 5.0);
}

// 3. 1-frame 冗余抗丢包：周期性单包丢失（每 3 包丢 1 包）应 100% 无损恢复，PLC == 0。
void test_redundancy_recovers_single_packet_loss()
{
    pf::net::AudioEncoder encoder;
    pf::net::AudioReceiver receiver;
    std::string error;
    CHECK(encoder.init(pf::net::kAudioDefaultBitrateBps, error));
    CHECK(receiver.init(error));
    receiver.set_target_jitter_frames(2);

    std::array<float, pf::net::kAudioFrameFloats> pcm_in{};
    std::array<float, pf::net::kAudioFrameFloats> pcm_out{};
    uint8_t packet[pf::net::kMaxAudioPacketSize]{};

    uint32_t dropped = 0;
    uint32_t consumed = 0;
    constexpr uint32_t kTotal = 30;
    for (uint32_t seq = 0; seq < kTotal; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 520.0, 520.0);
        const size_t pkt_len = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000,
                                                     seq == 0, true, packet, sizeof(packet));
        CHECK(pkt_len > 0);

        // 丢掉 seq = 3, 6, 9, 12, 15, 18, 21, 24（都是单包丢包，后续包携带着它们的 prev_payload）
        if (seq >= 3 && seq <= 24 && (seq % 3 == 0)) {
            ++dropped;
        } else {
            CHECK(receiver.on_packet(packet, pkt_len));
        }

        // 模拟真实声卡以恒定 10 ms 节拍消费，滞后发送端 20 ms（2 帧抖动缓冲）：
        // 当 seq=3 丢失时，tick 3 消费 seq=1，tick 4 收到 seq=4（携 prev=3 救回 3）并消费 seq=2，
        // tick 5 就能无损播放出被救回的 seq=3，全程零 PLC。
        if (seq >= 2) {
            const uint32_t got = receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples);
            CHECK(got == pf::net::kAudioFrameSamples);
            ++consumed;
        }
    }

    // 精确排干最后留在抖动缓冲里的 2 帧（seq = 28, 29）
    while (consumed < kTotal) {
        const uint32_t got = receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples);
        CHECK(got == pf::net::kAudioFrameSamples);
        ++consumed;
    }

    const pf::net::AudioReceiverStats st = receiver.stats();
    CHECK(dropped == 8u);
    CHECK(st.frames_recovered == dropped);
    CHECK(st.frames_decoded == kTotal);
    CHECK(st.frames_plc == 0u);
}

// 4. 连续突发丢包触发 Opus PLC；完全静默超过 5 帧后平滑淡出回到 idle；discontinuous 重新起播。
void test_burst_loss_plc_and_idle_fade()
{
    pf::net::AudioEncoder encoder;
    pf::net::AudioReceiver receiver;
    std::string error;
    CHECK(encoder.init(pf::net::kAudioDefaultBitrateBps, error));
    CHECK(receiver.init(error));
    receiver.set_target_jitter_frames(2);

    std::array<float, pf::net::kAudioFrameFloats> pcm_in{};
    std::array<float, pf::net::kAudioFrameFloats> pcm_out{};
    uint8_t packet[pf::net::kMaxAudioPacketSize]{};

    // 先喂 0..4 共 5 帧，读出 0, 1
    for (uint32_t seq = 0; seq < 5; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 440.0, 440.0);
        const size_t n = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000, seq == 0, false,
                                               packet, sizeof(packet));
        CHECK(n > 0 && receiver.on_packet(packet, n));
    }
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);

    // 读出剩余 2, 3, 4（共 5 帧真实解码）
    for (int i = 0; i < 3; ++i) {
        CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    }
    CHECK(receiver.stats().frames_decoded == 5u);
    CHECK(receiver.stats().frames_plc == 0u);

    // 对端停发：最多触发 5 帧 PLC，随后第 6 次读取返回 0（已进入 idle）
    for (int i = 0; i < 5; ++i) {
        CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    }
    CHECK(receiver.stats().frames_plc == 5u);
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == 0u);

    // 间隔一段时间后以 discontinuous=true 重新开始（序号跳跃到 200）
    for (uint32_t seq = 200; seq < 203; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 660.0, 660.0);
        const size_t n = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000, seq == 200,
                                               false, packet, sizeof(packet));
        CHECK(n > 0 && receiver.on_packet(packet, n));
    }
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    CHECK(receiver.stats().frames_decoded == 6u);
}

// 5. 乱序到达重排与时钟漂移溢出快进裁剪。
void test_out_of_order_and_overflow_trim()
{
    pf::net::AudioEncoder encoder;
    pf::net::AudioReceiver receiver;
    std::string error;
    CHECK(encoder.init(pf::net::kAudioDefaultBitrateBps, error));
    CHECK(receiver.init(error));
    receiver.set_target_jitter_frames(2);

    std::array<float, pf::net::kAudioFrameFloats> pcm_in{};
    std::array<float, pf::net::kAudioFrameFloats> pcm_out{};
    std::vector<std::vector<uint8_t>> packets(20);

    for (uint32_t seq = 0; seq < 20; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 440.0, 880.0);
        packets[seq].resize(pf::net::kMaxAudioPacketSize);
        const size_t n = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000, seq == 0, false,
                                               packets[seq].data(), packets[seq].size());
        CHECK(n > 0);
        packets[seq].resize(n);
    }

    // 乱序喂入前 6 帧：0, 2, 1, 4, 3, 5
    const std::array<uint32_t, 6> order = {0, 2, 1, 4, 3, 5};
    for (uint32_t idx : order) {
        CHECK(receiver.on_packet(packets[idx].data(), packets[idx].size()));
    }
    for (int i = 0; i < 4; ++i) {
        CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    }
    CHECK(receiver.stats().frames_decoded == 4u);
    CHECK(receiver.stats().frames_plc == 0u);

    // 一次性塞入 6..19 共 14 帧（远超 target + slack = 6 帧），触发防漂移溢出裁剪
    for (uint32_t seq = 6; seq < 20; ++seq) {
        CHECK(receiver.on_packet(packets[seq].data(), packets[seq].size()));
    }
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    CHECK(receiver.stats().frames_dropped_overflow > 0u);
}

// 6. 与现有 MediaEncryptor/MediaDecryptor（AES-256-GCM + 防重放窗口）组合端到端验证。
void test_encrypted_aead_audio_pipeline()
{
    std::array<uint8_t, 32> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(0x30u + i);
    }
    pf::net::MediaEncryptor tx;
    pf::net::MediaDecryptor rx;
    std::string error;
    CHECK(tx.reset(key));
    CHECK(rx.reset(key));

    pf::net::AudioEncoder encoder;
    pf::net::AudioReceiver receiver;
    CHECK(encoder.init(pf::net::kAudioDefaultBitrateBps, error));
    CHECK(receiver.init(error));
    receiver.set_target_jitter_frames(2);

    std::array<float, pf::net::kAudioFrameFloats> pcm_in{};
    uint8_t plain[pf::net::kMaxAudioPacketSize]{};
    uint8_t wire[pf::net::kMaxDatagram]{};
    uint8_t decrypted[pf::net::kMaxDatagram]{};

    std::vector<uint8_t> saved_wire;
    for (uint32_t seq = 0; seq < 6; ++seq) {
        fill_stereo_tone(pcm_in.data(), seq, 440.0, 880.0);
        const size_t plain_len = encoder.encode_packet(pcm_in.data(), seq, static_cast<int64_t>(seq) * 10000, seq == 0,
                                                       true, plain, sizeof(plain));
        CHECK(plain_len > 0);
        size_t wire_len = 0;
        CHECK(tx.encrypt(plain, plain_len, wire, sizeof(wire), wire_len));
        CHECK(wire_len == plain_len + pf::net::kMediaCipherOverhead);
        CHECK(wire_len <= pf::net::kMaxDatagram);

        if (seq == 2) {
            saved_wire.assign(wire, wire + wire_len);
            // 篡改密文 1 bit 必须被 AEAD 拒绝
            std::vector<uint8_t> tampered = saved_wire;
            tampered[tampered.size() / 2] ^= 0x01u;
            size_t bad_len = 0;
            CHECK(rx.decrypt(tampered.data(), tampered.size(), decrypted, sizeof(decrypted), bad_len)
                  == pf::net::MediaDecryptStatus::auth_failed);
            CHECK(bad_len == 0);
        }

        size_t dec_len = 0;
        CHECK(rx.decrypt(wire, wire_len, decrypted, sizeof(decrypted), dec_len) == pf::net::MediaDecryptStatus::ok);
        CHECK(dec_len == plain_len);
        pf::net::PacketType type{};
        CHECK(pf::net::classify(decrypted, dec_len, type));
        CHECK(type == pf::net::PacketType::audio);
        CHECK(receiver.on_packet(decrypted, dec_len));
    }

    // 重放已收过的包必须被防重放窗口拒绝
    CHECK(!saved_wire.empty());
    size_t replay_len = 0;
    CHECK(rx.decrypt(saved_wire.data(), saved_wire.size(), decrypted, sizeof(decrypted), replay_len)
          == pf::net::MediaDecryptStatus::replayed);
    CHECK(replay_len == 0);

    std::array<float, pf::net::kAudioFrameFloats> pcm_out{};
    CHECK(receiver.read_pcm(pcm_out.data(), pf::net::kAudioFrameSamples) == pf::net::kAudioFrameSamples);
    CHECK(receiver.stats().packets_received == 6u);
    CHECK(receiver.stats().frames_decoded == 1u);
}

#if defined(_WIN32)
// 7. Windows WASAPI Loopback 初始化烟雾 + 真实 pf_host <-> pf_session 启用音频连接测试。
void test_wasapi_and_e2e_host_session_audio()
{
    // (a) WASAPI Loopback 初始化与排干烟雾（无播放设备的机器允许 no_device，但绝不崩溃）
    {
        pf::win::WasapiLoopbackCapture cap;
        std::string error;
        const bool opened = cap.open(error);
        if (opened) {
            CHECK(cap.active());
            CHECK(cap.source_sample_rate() > 0);
            CHECK(cap.source_channels() > 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            const auto st = cap.poll(pf_clock_now_us(), [](const float *, int64_t, bool) {}, error);
            CHECK(st == pf::win::WasapiLoopbackCapture::PollStatus::ok
                  || st == pf::win::WasapiLoopbackCapture::PollStatus::device_changed);
            cap.close();
            CHECK(!cap.active());
        } else {
            std::fprintf(stderr, "audio_channel_test: WASAPI loopback skipped (%s)\n", error.c_str());
        }
    }

    // (b) 真实双端 pf_host(enable_audio=1) <-> pf_session：验证 host 状态与 session read_audio 线程安全无崩溃。
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                         &device, &level, &ctx);
    if (FAILED(hr)) {
        std::fprintf(stderr, "audio_channel_test: skipping E2E (no hardware D3D11)\n");
        return;
    }

    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / ("playfast_audio_e2e_" + std::to_string(pf_clock_now_us()));
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);
    const std::string data_dir_str = tmp_dir.string();

    pf_host_config host_cfg{};
    host_cfg.bind_address = "127.0.0.1";
    host_cfg.port = 37891;
    host_cfg.device_id = "666888111";
    host_cfg.access_code = "AuD10Tst";
    host_cfg.data_dir = data_dir_str.c_str();
    host_cfg.inject_input = 0u;
    host_cfg.enable_audio = 1u;
    host_cfg.audio_bitrate_kbps = 128u;

    pf_host *host = nullptr;
    const pf_result hr_host = pf_host_create(&host_cfg, &host);
    if (hr_host == PF_ERR_UNSUPPORTED || hr_host == PF_ERR_NOT_FOUND) {
        std::fprintf(stderr, "audio_channel_test: skipping E2E (%s)\n", pf_result_string(hr_host));
        std::filesystem::remove_all(tmp_dir, ec);
        return;
    }
    CHECK(hr_host == PF_OK && host != nullptr);

    pf_host_status hst{};
    CHECK(pf_host_get_status(host, &hst) == PF_OK);
    CHECK(hst.audio_enabled == 1u);

    const std::string target = "127.0.0.1:" + std::to_string(hst.port);
    pf_session_config sess_cfg{};
    sess_cfg.host = target.c_str();
    sess_cfg.d3d11_device = device.Get();
    sess_cfg.access_code = host_cfg.access_code;
    sess_cfg.device_id = host_cfg.device_id;
    sess_cfg.cert_fingerprint = hst.cert_fingerprint;

    pf_session *session = nullptr;
    const pf_result sr = pf_session_create(&sess_cfg, &session);
    CHECK(sr == PF_OK && session != nullptr);

    // 等待 QUIC 握手连接完成并顺带拉取视频帧与音频（即使机器当前无声播放，read_audio 也应安全返回 0 帧）
    bool connected = false;
    std::array<float, pf::net::kAudioFrameFloats> pcm{};
    for (int i = 0; i < 60; ++i) {
        pf_frame frame{};
        const pf_result fr = pf_session_acquire_frame(session, 50, &frame);
        CHECK(fr == PF_OK || fr == PF_NO_FRAME);

        uint32_t got = 999;
        CHECK(pf_session_read_audio(session, pcm.data(), pf::net::kAudioFrameSamples, &got) == PF_OK);
        CHECK(got <= pf::net::kAudioFrameSamples);

        pf_session_stats sst{};
        CHECK(pf_session_get_stats(session, &sst) == PF_OK);
        if (sst.connected != 0) {
            connected = true;
            if (i >= 10) {
                break;
            }
        }
    }
    CHECK(connected);

    pf_session_destroy(session);
    pf_host_destroy(host);
    std::filesystem::remove_all(tmp_dir, ec);
}
#endif

} // namespace

int main()
{
    test_wire_format_and_validation();
    test_opus_roundtrip_and_non_aligned_reads();
    test_redundancy_recovers_single_packet_loss();
    test_burst_loss_plc_and_idle_fade();
    test_out_of_order_and_overflow_trim();
    test_encrypted_aead_audio_pipeline();
#if defined(_WIN32)
    test_wasapi_and_e2e_host_session_audio();
#endif

    if (failures != 0) {
        std::fprintf(stderr, "audio_channel_test: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("audio_channel_test passed");
    return 0;
}
